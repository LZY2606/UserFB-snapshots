"""Extreme-event extraction using the Peaks Over Threshold method."""

import logging
import warnings
from typing import Any, Generator, Literal, Optional, Union

import numpy as np
import pandas as pd

logger = logging.getLogger(__name__)


def _sampling_step(ts: pd.Series) -> pd.Timedelta:
    """Median spacing between consecutive timestamps.

    Retained for backwards compatibility with callers (e.g. the plotting
    module) that used it together with :func:`_generate_clusters`.
    """
    if len(ts) < 2:
        return pd.Timedelta(1, unit="s")
    return pd.Timedelta(np.median(np.diff(ts.index.values)))


def _window_to_nanoseconds(r: Union[pd.Timedelta, Any]) -> int:
    """Parse a declustering window and return its length in nanoseconds."""
    if not isinstance(r, pd.Timedelta):
        try:
            r = pd.to_timedelta(r)
        except Exception as error:
            raise ValueError(
                f"invalid value in {r} for the 'r' argument"
            ) from error
    return int(r.value)


def _index_to_nanoseconds(index: pd.Index) -> np.ndarray:
    """Return datetime `index` as int64 nanoseconds since the epoch.

    Pandas 3 can represent ``DatetimeIndex`` with microsecond resolution,
    while ``pandas.Timedelta.value`` is always nanoseconds. Normalizing the
    timestamps to ``datetime64[ns]`` keeps real-time arithmetic independent
    of the index resolution and of the sampling rate of the record.
    """
    return np.asarray(index, dtype="datetime64[ns]").view(np.int64)


def _cluster_break_indices(times_ns: np.ndarray, r_ns: int) -> np.ndarray:
    """Indices `i` of consecutive exceedance pairs that split clusters.

    A split happens when the *real* elapsed time between two consecutive
    exceedances is strictly greater than the window ``r``. A gap exactly
    equal to ``r`` does not split, preserving the historical convention.
    """
    if times_ns.size < 2:
        return np.empty(0, dtype=np.intp)
    return np.flatnonzero(np.diff(times_ns) > r_ns)


def _generate_clusters(
    exceedances: pd.Series,
    r: Union[pd.Timedelta, Any],
    positions: Optional[np.ndarray] = None,
    sampling_step: Optional[pd.Timedelta] = None,
) -> Generator[pd.Series, None, None]:
    """
    Generate clusters of exceedances.

    Clustering is driven by the real time gaps between consecutive
    exceedances: successive exceedances no more than ``r`` apart belong to
    the same cluster. The ``positions`` and ``sampling_step`` arguments are
    accepted for backwards compatibility but no longer affect clustering
    (they described the old sample-count based implementation, which was
    wrong for irregularly sampled or stitched records).

    Parameters
    ----------
    exceedances : pandas.Series
        Series of exceedance values indexed by their timestamps.
    r : pandas.Timedelta or value convertible to timedelta
        Duration of the declustering window.
    positions : numpy.ndarray, optional
        Unused, kept for API compatibility.
    sampling_step : pandas.Timedelta, optional
        Unused, kept for API compatibility.

    Yields
    ------
    cluster : pandas.Series
        Exceedances belonging to one cluster, in chronological order.

    """
    r_ns = _window_to_nanoseconds(r)

    # There can be no clusters if there are no exceedances
    if len(exceedances) == 0:
        return
    # There can be only one cluster if there is only one exceedance
    if len(exceedances) == 1:
        yield exceedances
        return

    # Locate clusters separated by real-time gaps strictly larger than `r`
    gap_indices = _cluster_break_indices(
        _index_to_nanoseconds(exceedances.index), r_ns
    )
    if gap_indices.size == 0:
        # All exceedances fall within the same cluster
        yield exceedances
    else:
        for i, gap_index in enumerate(gap_indices):
            if i == 0:
                # First cluster contains all values left from the gap
                yield exceedances.iloc[: gap_index + 1]
            else:
                # Other clusters contain values between previous and current gaps
                yield exceedances.iloc[gap_indices[i - 1] + 1 : gap_index + 1]

        # Last cluster contains all values right from the last gap
        yield exceedances.iloc[gap_indices[-1] + 1 :]


def get_extremes_peaks_over_threshold(
    ts: pd.Series,
    extremes_type: Literal["high", "low"],
    threshold: float,
    r: Union[pd.Timedelta, Any] = "24h",
) -> pd.Series:
    """
    Get extreme events from time series using the Peaks Over Threshold method.

    Parameters
    ----------
    ts : pandas.Series
        Time series of the signal.
    extremes_type : str
        high - get extreme high values (above threshold)
        low - get extreme low values (below threshold)
    threshold : float
        Threshold used to find exceedances.
    r : pandas.Timedelta or value convertible to timedelta, optional
        Duration of window used to decluster the exceedances.
        By default r='24h' (24 hours).
        See pandas.to_timedelta for more information.

    Returns
    -------
    extremes : pandas.Series
        Time series of extreme events.

    """
    logger.debug(
        "collecting peaks-over-threshold extreme events using "
        "extremes_type=%s, threshold=%s, r=%s",
        extremes_type,
        threshold,
        r,
    )

    if extremes_type not in ["high", "low"]:
        raise ValueError(
            f"invalid value in '{extremes_type}' for the 'extremes_type' argument"
        )

    r_ns = _window_to_nanoseconds(r)

    # Work on plain arrays: the clustering decision is based on real time
    # differences between exceedance timestamps, so the result is invariant
    # to the sampling rate, to inserted sub-threshold readings and to the
    # density of calm portions of the record.
    values = np.asarray(ts.values)
    times_ns = _index_to_nanoseconds(ts.index)

    # Get exceedances (strict inequality, as in the original implementation)
    if extremes_type == "high":
        is_exceedance = values > threshold
    else:
        is_exceedance = values < threshold
    positions = np.flatnonzero(is_exceedance)
    logger.debug("found %d exceedances", positions.size)

    if positions.size == 0:
        warnings.warn(
            f"Threshold value '{threshold}' is too {extremes_type} "
            f"and results in zero extreme values"
        )
        return pd.Series(
            data=[],
            index=pd.Index(data=[], name=ts.index.name or "date-time"),
            dtype=np.float64,
            name=ts.name or "extreme values",
        )

    exceedance_times_ns = times_ns[positions]
    exceedance_values = values[positions]

    # Split the ordered exceedances into clusters at real-time gaps > r.
    break_after = _cluster_break_indices(exceedance_times_ns, r_ns)
    cluster_starts = np.concatenate(([0], break_after + 1))
    cluster_ends = np.concatenate((break_after + 1, [positions.size]))

    # Select min or max (depending on `extremes_type`) within each cluster.
    # `argmax`/`argmin` return the first occurrence of a tie, matching
    # `pandas.Series.idxmax`/`idxmin` used by the original implementation.
    event_within_cluster = np.empty(cluster_starts.size, dtype=np.intp)
    if extremes_type == "high":
        for cluster_index, (start, end) in enumerate(
            zip(cluster_starts, cluster_ends)
        ):
            event_within_cluster[cluster_index] = start + int(
                np.argmax(exceedance_values[start:end])
            )
    else:
        for cluster_index, (start, end) in enumerate(
            zip(cluster_starts, cluster_ends)
        ):
            event_within_cluster[cluster_index] = start + int(
                np.argmin(exceedance_values[start:end])
            )

    event_positions = positions[event_within_cluster]
    extreme_values = values[event_positions]
    extreme_indices = ts.index[event_positions]

    logger.debug(
        "successfully collected %d extreme events",
        len(extreme_values),
    )
    return pd.Series(
        data=extreme_values,
        index=pd.Index(data=extreme_indices, name=ts.index.name or "date-time"),
        dtype=np.float64,
        name=ts.name or "extreme values",
    )
