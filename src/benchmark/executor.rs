#[cfg(windows)]
use std::os::windows::process::CommandExt;
use std::process::ExitStatus;

use crate::benchmark::measurement::Measurement;
use crate::command::Command;
use crate::options::{CmdFailureAction, CommandOutputPolicy, Options, OutputStyleOption, Shell};
use crate::output::progress_bar::get_progress_bar;
use crate::quantity::statistics::{mean, median};
use crate::quantity::{second, Information, Time, Zero};
use crate::timer::execute_and_measure;
use crate::util::randomized_environment_offset;

use anyhow::{bail, Context, Result};

#[derive(Clone, Copy)]
pub enum BenchmarkIteration {
    NonBenchmarkRun,
    Warmup(u64),
    Benchmark(u64),
}

impl BenchmarkIteration {
    pub fn to_env_var_value(&self) -> Option<String> {
        match self {
            BenchmarkIteration::NonBenchmarkRun => None,
            BenchmarkIteration::Warmup(i) => Some(format!("warmup-{}", i)),
            BenchmarkIteration::Benchmark(i) => Some(format!("{}", i)),
        }
    }
}

pub trait Executor {
    /// Run the given command and measure the execution time
    fn run_command_and_measure(
        &self,
        command: &Command<'_>,
        iteration: BenchmarkIteration,
        command_failure_action: Option<CmdFailureAction>,
        output_policy: &CommandOutputPolicy,
    ) -> Result<Measurement>;

    /// Run a lifecycle command through a shell, always treating failures as errors.
    fn run_intermediate_command_and_measure(
        &self,
        command: &Command<'_>,
        iteration: BenchmarkIteration,
        output_policy: &CommandOutputPolicy,
    ) -> Result<Measurement> {
        self.run_command_and_measure(
            command,
            iteration,
            Some(CmdFailureAction::RaiseError),
            output_policy,
        )
    }

    /// Perform a calibration of this executor. For example,
    /// when running commands through a shell, we need to
    /// measure the shell spawning time separately in order
    /// to subtract it from the full runtime later.
    fn calibrate(&mut self) -> Result<()>;

    /// Return the time overhead for this executor when
    /// performing a measurement. This should return the time
    /// that is being used in addition to the actual runtime
    /// of the command.
    fn time_overhead(&self) -> Time;
}

fn run_command_and_measure_common(
    mut command: std::process::Command,
    iteration: BenchmarkIteration,
    command_failure_action: Option<CmdFailureAction>,
    options: &Options,
    command_output_policy: &CommandOutputPolicy,
    command_name: &str,
    collect_hardware_counters: bool,
) -> Result<Measurement> {
    let stdin = options.command_input_policy.get_stdin()?;
    let (stdout, stderr) = command_output_policy.get_stdout_stderr()?;
    command.stdin(stdin).stdout(stdout).stderr(stderr);

    command.env(
        "HYPERFINE_RANDOMIZED_ENVIRONMENT_OFFSET",
        randomized_environment_offset::value(),
    );

    if let Some(value) = iteration.to_env_var_value() {
        command.env("HYPERFINE_ITERATION", value);
    }

    let measurement = execute_and_measure(command, collect_hardware_counters)
        .with_context(|| format!("Failed to run command '{command_name}'"))?;

    if !measurement.exit_status.success() {
        use crate::util::exit_code::extract_exit_code;

        let show_ignore_failure_hint = command_failure_action.is_none();
        let should_fail = match command_failure_action
            .as_ref()
            .unwrap_or(&options.command_failure_action)
        {
            CmdFailureAction::RaiseError => true,
            CmdFailureAction::IgnoreAllFailures => false,
            CmdFailureAction::IgnoreSpecificFailures(codes) => {
                // Only fail if the exit code is not in the list of codes to ignore
                if let Some(exit_code) = extract_exit_code(measurement.exit_status) {
                    !codes.contains(&exit_code)
                } else {
                    // If we can't extract an exit code, treat it as a failure
                    true
                }
            }
        };

        if should_fail {
            let when = match iteration {
                BenchmarkIteration::NonBenchmarkRun => "a non-benchmark run".to_string(),
                BenchmarkIteration::Warmup(0) => "the first warmup run".to_string(),
                BenchmarkIteration::Warmup(i) => format!("warmup iteration {i}"),
                BenchmarkIteration::Benchmark(0) => "the first benchmark run".to_string(),
                BenchmarkIteration::Benchmark(i) => format!("benchmark iteration {i}"),
            };
            let cause = measurement.exit_status.code().map_or_else(
                || "was terminated by a signal".to_owned(),
                |code| format!("terminated with non-zero exit code {code}"),
            );
            let hint = if show_ignore_failure_hint {
                " Use the '-i'/'--ignore-failure' option if you want to ignore this. \
                 Alternatively, use the '--show-output' option to debug what went wrong."
            } else {
                " Use the '--show-output' option to debug what went wrong."
            };
            bail!("Command '{command_name}' {cause} in {when}.{hint}");
        }
    }

    Ok(measurement)
}

pub struct RawExecutor<'a> {
    options: &'a Options,
}

impl<'a> RawExecutor<'a> {
    pub fn new(options: &'a Options) -> Self {
        RawExecutor { options }
    }
}

impl Executor for RawExecutor<'_> {
    fn run_command_and_measure(
        &self,
        command: &Command<'_>,
        iteration: BenchmarkIteration,
        command_failure_action: Option<CmdFailureAction>,
        output_policy: &CommandOutputPolicy,
    ) -> Result<Measurement> {
        run_command_and_measure_common(
            command.get_command()?,
            iteration,
            command_failure_action,
            self.options,
            output_policy,
            &command.get_command_line(),
            matches!(iteration, BenchmarkIteration::Benchmark(_)),
        )
    }

    fn run_intermediate_command_and_measure(
        &self,
        command: &Command<'_>,
        iteration: BenchmarkIteration,
        output_policy: &CommandOutputPolicy,
    ) -> Result<Measurement> {
        // Keep shell startup in the hook's duration: raw benchmarks have no
        // calibrated shell overhead to add back when estimating the run count.
        ShellExecutor::new(&Shell::platform_default(), self.options)
            .run_intermediate_command_and_measure(command, iteration, output_policy)
    }

    fn calibrate(&mut self) -> Result<()> {
        Ok(())
    }

    fn time_overhead(&self) -> Time {
        Time::zero()
    }
}

pub struct ShellExecutor<'a> {
    options: &'a Options,
    shell: &'a Shell,
    shell_spawning_time: Option<Measurement>,
}

impl<'a> ShellExecutor<'a> {
    pub fn new(shell: &'a Shell, options: &'a Options) -> Self {
        ShellExecutor {
            shell,
            options,
            shell_spawning_time: None,
        }
    }
}

impl Executor for ShellExecutor<'_> {
    fn run_command_and_measure(
        &self,
        command: &Command<'_>,
        iteration: BenchmarkIteration,
        command_failure_action: Option<CmdFailureAction>,
        output_policy: &CommandOutputPolicy,
    ) -> Result<Measurement> {
        let on_windows_cmd = cfg!(windows) && *self.shell == Shell::Default("cmd.exe");
        let mut command_builder = self.shell.command();
        command_builder.envs(command.get_environment());
        command_builder.arg(if on_windows_cmd { "/C" } else { "-c" });

        // Windows needs special treatment for its behavior on parsing cmd arguments
        if on_windows_cmd {
            #[cfg(windows)]
            command_builder.raw_arg(command.get_command_line());
        } else {
            command_builder.arg(command.get_command_line());
        }

        let mut measurement = run_command_and_measure_common(
            command_builder,
            iteration,
            command_failure_action,
            self.options,
            output_policy,
            &command.get_command_line(),
            false,
        )?;

        // Subtract shell spawning time
        fn ensure_non_negative(time: Time) -> Time {
            if time < Time::zero() {
                Time::zero()
            } else {
                time
            }
        }

        if let Some(ref spawning_time) = self.shell_spawning_time {
            measurement.time_wall_clock =
                ensure_non_negative(measurement.time_wall_clock - spawning_time.time_wall_clock);
            measurement.time_user =
                ensure_non_negative(measurement.time_user - spawning_time.time_user);
            measurement.time_system =
                ensure_non_negative(measurement.time_system - spawning_time.time_system);
            measurement.time_cpu = measurement.time_user + measurement.time_system;
        }

        Ok(measurement)
    }

    /// Measure the shell spawning overhead.
    ///
    /// The calibration runs the shell with an empty command
    /// ([`CALIBRATION_RUNS`] times, down from the previous fixed count of 50),
    /// which keeps the number of extra shells spawned solely to subtract
    /// shell overhead at or below 32 per hyperfine invocation on average.
    ///
    /// A plain mean over *all* calibration samples is not a good estimate for
    /// shells whose startup cost is non-stationary: a few very slow first
    /// starts (cold caches, freshly booted runners) or a long warm-up phase
    /// inflate the mean even though the shell is fast by the time the real
    /// benchmark runs. Subtracting that inflated value over-corrects and
    /// reports command CPU times that are too low (often clamped to zero).
    /// [`shell_overhead_measurement`] therefore estimates the settled
    /// overhead from the recent calibration suffix instead.
    fn calibrate(&mut self) -> Result<()> {
        let progress_bar = if self.options.output_style != OutputStyleOption::Disabled {
            Some(get_progress_bar(
                CALIBRATION_RUNS,
                "Measuring shell spawning time",
                self.options.output_style,
            ))
        } else {
            None
        };

        let mut samples: Vec<Measurement> = Vec::with_capacity(CALIBRATION_RUNS as usize);

        for _ in 0..CALIBRATION_RUNS {
            // Just run the shell without any command
            let measurement = self.run_command_and_measure(
                &Command::new(None, ""),
                BenchmarkIteration::NonBenchmarkRun,
                None,
                &CommandOutputPolicy::Null,
            );

            match measurement {
                Err(_) => {
                    let shell_cmd = if cfg!(windows) {
                        format!("{} /C \"\"", self.shell)
                    } else {
                        format!("{} -c \"\"", self.shell)
                    };

                    bail!(
                        "Could not measure shell execution time. Make sure you can run '{}'.",
                        shell_cmd
                    );
                }
                Ok(result) => {
                    samples.push(result);
                }
            }

            if let Some(bar) = progress_bar.as_ref() {
                bar.inc(1)
            }
        }

        if let Some(bar) = progress_bar.as_ref() {
            bar.finish_and_clear()
        }

        self.shell_spawning_time = Some(shell_overhead_measurement(&samples));

        Ok(())
    }

    fn time_overhead(&self) -> Time {
        self.shell_spawning_time.as_ref().unwrap().time_wall_clock
    }
}

/// Number of empty-shell calibration runs per hyperfine invocation.
///
/// This is the budget for shells spawned solely to measure and later subtract
/// the shell's own startup overhead: 32 (the accepted average limit) instead
/// of the historical fixed count of 50.
const CALIBRATION_RUNS: u64 = 32;

/// Number of most recent calibration samples used as the robust reference
/// level for the settled shell overhead (their median) and as the averaging
/// window. The short trailing window tracks the shell's state during the
/// benchmark and excludes early cold-start / warm-up samples.
const CALIBRATION_WINDOW: usize = 12;

/// A calibration sample whose CPU time exceeds the recent median by more than
/// this is treated as part of the one-time cold-start / warm-up prefix rather
/// than the settled overhead. The threshold is relative to the measured
/// recent level, so it adapts to shells with a high but stable baseline.
const CALIBRATION_TRANSIENT_TOLERANCE_SECONDS: f64 = 0.005;

fn measurement_cpu_time(measurement: &Measurement) -> Time {
    measurement.time_user + measurement.time_system
}

/// Build the representative shell overhead measurement from the calibration
/// samples (in invocation order).
///
/// The recent settled level is the median CPU time of the last
/// [`CALIBRATION_WINDOW`] samples (the median is insensitive to the occasional
/// slow spike). Any leading run of samples clearly above that level is the
/// shell's cold-start / warm-up prefix and is discarded. The overhead is then
/// the mean of the most recent settled suffix (at least the last
/// [`CALIBRATION_WINDOW`] samples), which tracks the shell's state during the
/// benchmark; recurring periodic spikes that some shells exhibit every few
/// invocations stay represented in that mean (they are not a leading run,
/// since the first invocations are fast).
fn shell_overhead_measurement(samples: &[Measurement]) -> Measurement {
    let count = samples.len();
    let window = CALIBRATION_WINDOW.min(count);

    let recent_median = median(samples[count - window..].iter().map(measurement_cpu_time));
    let transient_threshold =
        recent_median + Time::new::<second>(CALIBRATION_TRANSIENT_TOLERANCE_SECONDS);

    let mut cut = 0usize;
    while cut < count && measurement_cpu_time(&samples[cut]) > transient_threshold {
        cut += 1;
    }

    let tail_start = cut.max(count - window);
    let tail = &samples[tail_start..];

    let time_wall_clock = mean(tail.iter().map(|m| m.time_wall_clock));
    let time_user = mean(tail.iter().map(|m| m.time_user));
    let time_system = mean(tail.iter().map(|m| m.time_system));

    Measurement {
        time_wall_clock,
        time_cpu: time_user + time_system,
        time_user,
        time_system,
        memory_peak_resident: None,
        hardware_counters: Default::default(),
        exit_status: ExitStatus::default(),
    }
}

#[derive(Clone)]
pub struct MockExecutor {
    shell: Option<String>,
}

impl MockExecutor {
    pub fn new(shell: Option<String>) -> Self {
        MockExecutor { shell }
    }

    fn extract_time<S: AsRef<str>>(sleep_command: S) -> Time {
        assert!(sleep_command.as_ref().starts_with("sleep "));
        Time::new::<second>(
            sleep_command
                .as_ref()
                .trim_start_matches("sleep ")
                .parse::<f64>()
                .unwrap(),
        )
    }
}

impl Executor for MockExecutor {
    fn run_command_and_measure(
        &self,
        command: &Command<'_>,
        _iteration: BenchmarkIteration,
        _command_failure_action: Option<CmdFailureAction>,
        _output_policy: &CommandOutputPolicy,
    ) -> Result<Measurement> {
        #[cfg(unix)]
        let exit_status = {
            use std::os::unix::process::ExitStatusExt;
            ExitStatus::from_raw(0)
        };

        #[cfg(windows)]
        let exit_status = {
            use std::os::windows::process::ExitStatusExt;
            ExitStatus::from_raw(0)
        };

        Ok(Measurement {
            time_wall_clock: Self::extract_time(command.get_command_line()),
            time_cpu: Time::zero(),
            time_user: Time::zero(),
            time_system: Time::zero(),
            memory_peak_resident: Some(Information::zero()),
            hardware_counters: Default::default(),
            exit_status,
        })
    }

    fn calibrate(&mut self) -> Result<()> {
        Ok(())
    }

    fn time_overhead(&self) -> Time {
        match &self.shell {
            None => Time::zero(),
            Some(shell) => Self::extract_time(shell),
        }
    }
}

#[test]
fn test_mock_executor_extract_time() {
    assert_eq!(
        MockExecutor::extract_time("sleep 0.1"),
        Time::new::<second>(0.1)
    );
}

#[cfg(test)]
fn calibration_sample(cpu_seconds: f64) -> Measurement {
    Measurement {
        time_wall_clock: Time::new::<second>(cpu_seconds),
        time_cpu: Time::new::<second>(cpu_seconds),
        time_user: Time::new::<second>(cpu_seconds),
        time_system: Time::zero(),
        ..Measurement::default()
    }
}

#[cfg(test)]
fn assert_time_close(actual: Time, expected_seconds: f64, tolerance_seconds: f64) {
    let difference = (actual.get::<second>() - expected_seconds).abs();
    assert!(
        difference <= tolerance_seconds,
        "expected ~{expected_seconds}s ± {tolerance_seconds}s, got {}s",
        actual.get::<second>()
    );
}

#[test]
fn trailing_window_excludes_early_cold_starts() {
    // Three very slow first starts (cold caches), then a fast steady shell.
    let samples: Vec<Measurement> = (0..32)
        .map(|i| calibration_sample(if i < 3 { 0.150 } else { 0.006 }))
        .collect();

    let overhead = shell_overhead_measurement(&samples);
    // The leading cold run is discarded and the estimate is the settled tail.
    assert_time_close(overhead.time_cpu, 0.006, 1e-9);
    assert_time_close(overhead.time_wall_clock, 0.006, 1e-9);
}

#[test]
fn trailing_window_keeps_periodic_spikes_represented() {
    // Steady 6 ms baseline with a ~20 ms spike every fifth invocation.
    let samples: Vec<Measurement> = (0..32)
        .map(|i| calibration_sample(if (i + 1) % 5 == 0 { 0.026 } else { 0.006 }))
        .collect();

    let overhead = shell_overhead_measurement(&samples);
    // No leading transient run is cut (the first sample is at the baseline),
    // so the last 12 samples (indices 20..31) are averaged. They contain two
    // spikes at indices 24 and 29: (2 * 26 ms + 10 * 6 ms) / 12 = 9.333 ms.
    assert_time_close(overhead.time_cpu, 0.009_333_333, 1e-6);
}

#[test]
fn overhead_follows_gradual_warmup_to_plateau() {
    // A shell that gets faster on every start: the first 24 samples decay
    // linearly from 126 ms to 11 ms, then the last 8 sit at the 6 ms floor.
    let samples: Vec<Measurement> = (0..32)
        .map(|i| {
            let cpu = if i < 24 {
                0.006 + (24 - i) as f64 * 0.005
            } else {
                0.006
            };
            calibration_sample(cpu)
        })
        .collect();

    let overhead = shell_overhead_measurement(&samples);
    // The detector cuts the elevated prefix at index 23 and averages the
    // plateau suffix (one 11 ms tail sample plus eight 6 ms samples):
    // (0.011 + 8 * 0.006) / 9 = 6.556 ms.
    assert_time_close(overhead.time_cpu, 0.006_555_556, 2e-4);
}

#[test]
fn overhead_with_a_single_sample() {
    let samples = vec![calibration_sample(0.012)];
    let overhead = shell_overhead_measurement(&samples);
    assert_time_close(overhead.time_cpu, 0.012, 1e-9);
    assert_time_close(overhead.time_user, 0.012, 1e-9);
    assert_time_close(overhead.time_system, 0.0, 1e-9);
}
