use workdir::Workdir;

// This macro takes *two* identifiers: one for the test with headers
// and another for the test without headers.
macro_rules! join_test {
    ($name:ident, $fun:expr) => (
        mod $name {
            use std::process;

            use workdir::Workdir;
            use super::{make_rows, setup};

            #[test]
            fn headers() {
                let wrk = setup(stringify!($name), true);
                let mut cmd = wrk.command("join");
                cmd.args(&["city", "cities.csv", "city", "places.csv"]);
                $fun(wrk, cmd, true);
            }

            #[test]
            fn no_headers() {
                let n = stringify!(concat_idents!($name, _no_headers));
                let wrk = setup(n, false);
                let mut cmd = wrk.command("join");
                cmd.arg("--no-headers");
                cmd.args(&["1", "cities.csv", "1", "places.csv"]);
                $fun(wrk, cmd, false);
            }
        }
    );
}

fn setup(name: &str, headers: bool) -> Workdir {
    let mut cities = vec![
        svec!["Boston", "MA"],
        svec!["New York", "NY"],
        svec!["San Francisco", "CA"],
        svec!["Buffalo", "NY"],
    ];
    let mut places = vec![
        svec!["Boston", "Logan Airport"],
        svec!["Boston", "Boston Garden"],
        svec!["Buffalo", "Ralph Wilson Stadium"],
        svec!["Orlando", "Disney World"],
    ];
    if headers { cities.insert(0, svec!["city", "state"]); }
    if headers { places.insert(0, svec!["city", "place"]); }

    let wrk = Workdir::new(name);
    wrk.create("cities.csv", cities);
    wrk.create("places.csv", places);
    wrk
}

fn make_rows(headers: bool, rows: Vec<Vec<String>>) -> Vec<Vec<String>> {
    let mut all_rows = vec![];
    if headers {
        all_rows.push(svec!["city", "state", "city", "place"]);
    }
    all_rows.extend(rows.into_iter());
    all_rows
}

join_test!(join_inner,
           |wrk: Workdir, mut cmd: process::Command, headers: bool| {
    let got: Vec<Vec<String>> = wrk.read_stdout(&mut cmd);
    let expected = make_rows(headers, vec![
        svec!["Boston", "MA", "Boston", "Logan Airport"],
        svec!["Boston", "MA", "Boston", "Boston Garden"],
        svec!["Buffalo", "NY", "Buffalo", "Ralph Wilson Stadium"],
    ]);
    assert_eq!(got, expected);
});

join_test!(join_outer_left,
           |wrk: Workdir, mut cmd: process::Command, headers: bool| {
    cmd.arg("--left");
    let got: Vec<Vec<String>> = wrk.read_stdout(&mut cmd);
    let expected = make_rows(headers, vec![
        svec!["Boston", "MA", "Boston", "Logan Airport"],
        svec!["Boston", "MA", "Boston", "Boston Garden"],
        svec!["New York", "NY", "", ""],
        svec!["San Francisco", "CA", "", ""],
        svec!["Buffalo", "NY", "Buffalo", "Ralph Wilson Stadium"],
    ]);
    assert_eq!(got, expected);
});

join_test!(join_outer_right,
           |wrk: Workdir, mut cmd: process::Command, headers: bool| {
    cmd.arg("--right");
    let got: Vec<Vec<String>> = wrk.read_stdout(&mut cmd);
    let expected = make_rows(headers, vec![
        svec!["Boston", "MA", "Boston", "Logan Airport"],
        svec!["Boston", "MA", "Boston", "Boston Garden"],
        svec!["Buffalo", "NY", "Buffalo", "Ralph Wilson Stadium"],
        svec!["", "", "Orlando", "Disney World"],
    ]);
    assert_eq!(got, expected);
});

join_test!(join_outer_full,
           |wrk: Workdir, mut cmd: process::Command, headers: bool| {
    cmd.arg("--full");
    let got: Vec<Vec<String>> = wrk.read_stdout(&mut cmd);
    let expected = make_rows(headers, vec![
        svec!["Boston", "MA", "Boston", "Logan Airport"],
        svec!["Boston", "MA", "Boston", "Boston Garden"],
        svec!["New York", "NY", "", ""],
        svec!["San Francisco", "CA", "", ""],
        svec!["Buffalo", "NY", "Buffalo", "Ralph Wilson Stadium"],
        svec!["", "", "Orlando", "Disney World"],
    ]);
    assert_eq!(got, expected);
});

#[test]
fn join_inner_issue11() {
    let a = vec![
        svec!["1", "2"],
        svec!["3", "4"],
        svec!["5", "6"],
    ];
    let b = vec![
        svec!["2", "1"],
        svec!["4", "3"],
        svec!["6", "5"],
    ];

    let wrk = Workdir::new("join_inner_issue11");
    wrk.create("a.csv", a);
    wrk.create("b.csv", b);

    let mut cmd = wrk.command("join");
    cmd.args(&["1,2", "a.csv", "2,1", "b.csv"]);

    let got: Vec<Vec<String>> = wrk.read_stdout(&mut cmd);
    let expected = vec![
        svec!["1", "2", "2", "1"],
        svec!["3", "4", "4", "3"],
        svec!["5", "6", "6", "5"],
    ];
    assert_eq!(got, expected);
}

#[test]
fn join_cross() {
    let wrk = Workdir::new("join_cross");
    wrk.create("letters.csv",
               vec![svec!["h1", "h2"], svec!["a", "b"], svec!["c", "d"]]);
    wrk.create("numbers.csv",
               vec![svec!["h3", "h4"], svec!["1", "2"], svec!["3", "4"]]);

    let mut cmd = wrk.command("join");
    cmd.arg("--cross")
       .args(&["", "letters.csv", "", "numbers.csv"]);
    let got: Vec<Vec<String>> = wrk.read_stdout(&mut cmd);
    let expected = vec![
        svec!["h1", "h2", "h3", "h4"],
        svec!["a", "b", "1", "2"],
        svec!["a", "b", "3", "4"],
        svec!["c", "d", "1", "2"],
        svec!["c", "d", "3", "4"],
    ];
    assert_eq!(got, expected);
}

#[test]
fn join_cross_no_headers() {
    let wrk = Workdir::new("join_cross_no_headers");
    wrk.create("letters.csv", vec![svec!["a", "b"], svec!["c", "d"]]);
    wrk.create("numbers.csv", vec![svec!["1", "2"], svec!["3", "4"]]);

    let mut cmd = wrk.command("join");
    cmd.arg("--cross").arg("--no-headers")
       .args(&["", "letters.csv", "", "numbers.csv"]);
    let got: Vec<Vec<String>> = wrk.read_stdout(&mut cmd);
    let expected = vec![
        svec!["a", "b", "1", "2"],
        svec!["a", "b", "3", "4"],
        svec!["c", "d", "1", "2"],
        svec!["c", "d", "3", "4"],
    ];
    assert_eq!(got, expected);
}

// Repeated keys in the catalog must be emitted in catalog (first appearance)
// order, once per matching left row.
#[test]
fn join_duplicate_keys_preserve_catalog_order() {
    let wrk = Workdir::new("join_dup_order");
    wrk.create("left.csv", vec![
        svec!["k", "l"],
        svec!["a", "1"],
    ]);
    wrk.create("right.csv", vec![
        svec!["k", "r"],
        svec!["a", "r1"],
        svec!["b", "x"],
        svec!["a", "r2"],
        svec!["a", "r3"],
    ]);

    let mut cmd = wrk.command("join");
    cmd.args(&["k", "left.csv", "k", "right.csv"]);
    let got: Vec<Vec<String>> = wrk.read_stdout(&mut cmd);
    let expected = vec![
        svec!["k", "l", "k", "r"],
        svec!["a", "1", "a", "r1"],
        svec!["a", "1", "a", "r2"],
        svec!["a", "1", "a", "r3"],
    ];
    assert_eq!(got, expected);
}

// Whitespace is trimmed on both sides, and empty keys are ignored unless
// --nulls is given.
#[test]
fn join_trim_and_empty_keys() {
    let wrk = Workdir::new("join_trim_empty");
    wrk.create("left.csv", vec![
        svec!["k", "l"],
        svec!["  abc  ", "1"],
        svec!["", "2"],
    ]);
    wrk.create("right.csv", vec![
        svec!["k", "r"],
        svec!["abc ", "9"],
        svec!["", "8"],
    ]);

    // Without --nulls: the trimmed "abc" matches, but empty keys are ignored,
    // so the empty left row is padded and the empty right row never matches.
    let mut cmd = wrk.command("join");
    cmd.arg("--left").args(&["k", "left.csv", "k", "right.csv"]);
    let got: Vec<Vec<String>> = wrk.read_stdout(&mut cmd);
    let expected = vec![
        svec!["k", "l", "k", "r"],
        svec!["  abc  ", "1", "abc ", "9"],
        svec!["", "2", "", ""],
    ];
    assert_eq!(got, expected);

    // With --nulls, empty keys join on the empty field.
    let mut cmd = wrk.command("join");
    cmd.arg("--left").arg("--nulls")
       .args(&["k", "left.csv", "k", "right.csv"]);
    let got: Vec<Vec<String>> = wrk.read_stdout(&mut cmd);
    let expected = vec![
        svec!["k", "l", "k", "r"],
        svec!["  abc  ", "1", "abc ", "9"],
        svec!["", "2", "", "8"],
    ];
    assert_eq!(got, expected);
}

// --no-case folds keys (using the first char of the lowercase expansion).
#[test]
fn join_no_case() {
    let wrk = Workdir::new("join_no_case");
    wrk.create("left.csv", vec![
        svec!["k", "l"],
        svec!["ABC", "1"],
        svec!["abc", "2"],
    ]);
    wrk.create("right.csv", vec![
        svec!["k", "r"],
        svec!["abc", "9"],
    ]);

    let mut cmd = wrk.command("join");
    cmd.arg("--left").arg("--no-case")
       .args(&["k", "left.csv", "k", "right.csv"]);
    let got: Vec<Vec<String>> = wrk.read_stdout(&mut cmd);
    let expected = vec![
        svec!["k", "l", "k", "r"],
        svec!["ABC", "1", "abc", "9"],
        svec!["abc", "2", "abc", "9"],
    ];
    assert_eq!(got, expected);
}

// Multi-column keys compare component by component: ("1","2") must not match
// ("1","3") even though a naive concatenation could collide elsewhere.
#[test]
fn join_multi_column_keys() {
    let wrk = Workdir::new("join_multi_col");
    wrk.create("left.csv", vec![
        svec!["k1", "k2", "l"],
        svec!["1", "2", "a"],
        svec!["1", "3", "b"],
        svec!["2", "2", "c"],
    ]);
    wrk.create("right.csv", vec![
        svec!["k1", "k2", "r"],
        svec!["1", "2", "x"],
        svec!["2", "2", "y"],
    ]);

    let mut cmd = wrk.command("join");
    cmd.args(&["k1,k2", "left.csv", "k1,k2", "right.csv"]);
    let got: Vec<Vec<String>> = wrk.read_stdout(&mut cmd);
    let expected = vec![
        svec!["k1", "k2", "l", "k1", "k2", "r"],
        svec!["1", "2", "a", "1", "2", "x"],
        svec!["2", "2", "c", "2", "2", "y"],
    ];
    assert_eq!(got, expected);
}

// A full outer join must still emit catalog rows whose keys are ineligible
// (empty key without --nulls): they are materialized but never indexed.
#[test]
fn join_full_emits_unindexed_catalog_rows() {
    let wrk = Workdir::new("join_full_unindexed");
    wrk.create("left.csv", vec![
        svec!["city", "state"],
        svec!["Boston", "MA"],
        svec!["", "NY"],
    ]);
    wrk.create("right.csv", vec![
        svec!["city", "place"],
        svec!["Boston", "Logan"],
        svec!["", "Nowhere"],
        svec!["Orlando", "Disney"],
    ]);

    let mut cmd = wrk.command("join");
    cmd.arg("--full").args(&["city", "left.csv", "city", "right.csv"]);
    let got: Vec<Vec<String>> = wrk.read_stdout(&mut cmd);
    let expected = vec![
        svec!["city", "state", "city", "place"],
        svec!["Boston", "MA", "Boston", "Logan"],
        svec!["", "NY", "", ""],
        svec!["", "", "", "Nowhere"],
        svec!["", "", "Orlando", "Disney"],
    ];
    assert_eq!(got, expected);
}

// Fields containing quotes, commas and embedded newlines round-trip exactly.
#[test]
fn join_quoted_fields() {
    let wrk = Workdir::new("join_quoted");
    wrk.create("left.csv", vec![
        svec!["k", "v"],
        svec!["a,b", "1"],
        svec!["line\nbreak", "2"],
        svec!["q\"q", "3"],
    ]);
    wrk.create("right.csv", vec![
        svec!["k", "w"],
        svec!["a,b", "9"],
        svec!["line\nbreak", "8"],
        svec!["q\"q", "7"],
    ]);

    let mut cmd = wrk.command("join");
    cmd.args(&["k", "left.csv", "k", "right.csv"]);
    let got: Vec<Vec<String>> = wrk.read_stdout(&mut cmd);
    let expected = vec![
        svec!["k", "v", "k", "w"],
        svec!["a,b", "1", "a,b", "9"],
        svec!["line\nbreak", "2", "line\nbreak", "8"],
        svec!["q\"q", "3", "q\"q", "7"],
    ];
    assert_eq!(got, expected);
}

// Non-UTF-8 byte sequences in keys are passed through untouched and still
// join byte-for-byte.
#[test]
fn join_non_utf8_keys() {
    let wrk = Workdir::new("join_non_utf8");
    let left = b"k,v\nSKU-\xff\xfe,1\nabc,2\n";
    let right = b"k,w\nSKU-\xff\xfe,9\nabc,8\n";
    ::std::fs::write(wrk.path("left.csv"), left).unwrap();
    ::std::fs::write(wrk.path("right.csv"), right).unwrap();

    let mut cmd = wrk.command("join");
    cmd.args(&["k", "left.csv", "k", "right.csv"]);
    let out = wrk.output(&mut cmd);
    let expected = b"k,v,k,w\nSKU-\xff\xfe,1,SKU-\xff\xfe,9\nabc,2,abc,8\n";
    assert_eq!(out.stdout.as_slice(), expected.as_slice());
}

// A ragged (unequal field count) record must fail with a non-zero exit code.
#[test]
fn join_ragged_record_errors() {
    let wrk = Workdir::new("join_ragged");
    // Written as raw bytes because the CSV writer itself rejects ragged rows.
    ::std::fs::write(
        wrk.path("left.csv"),
        b"k,v\n1,2\n3\n",
    ).unwrap();
    ::std::fs::write(
        wrk.path("right.csv"),
        b"k,w\n1,9\n",
    ).unwrap();

    let mut cmd = wrk.command("join");
    cmd.args(&["k", "left.csv", "k", "right.csv"]);
    wrk.assert_err(&mut cmd);
}
