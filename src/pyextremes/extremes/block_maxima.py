import logging
import warnings

from typing import Literal, Optional, Union

import numpy as np
import pandas as pd

logger = logging.getLogger(__name__)


class NoDataBlockWarning(Warning):
    pass


def _index_to_nanoseconds(index: pd.Index) -> np.ndarray:
    """Return datetime `index` as int64 nanoseconds since the epoch.

    Normalizing through ``datetime64[ns]`` makes the block assignment
    independent of the timestamp resolution used by the pandas version.
    """
    return np.asarray(index, dtype="datetime64[ns]").view(np.int64)


def get_extremes_block_maxima(
    ts: pd.Series,
    extremes_type: Literal["high", "low"],
    block_size: Union[str, pd.Timedelta] = "365.2425D",
    errors: Literal["raise", "ignore", "coerce"] = "raise",
    min_last_block: Optional[float] = None,
    min_block_count: Optional[int] = None,
) -> pd.Series:
    """
    Get extreme events from time series using the Block Maxima method.

    Parameters
    ----------
    ts : pandas.Series
        Time series of the signal.
    extremes_type : str
        high - get extreme high values (block maxima)
        low - get extreme low values (block minima)
    block_size : str or pandas.Timedelta, optional
        Block size (default='365.2425D').
        See pandas.to_timedelta for more information.
    errors : str, optional
        raise (default) - raise an exception when encountering a block with no data
        ignore - ignore blocks with no data.
            Unbiased choice: block maxima return periods depend only
            on block_size, so skipping empty blocks does not bias them
        coerce - get extreme values for blocks with no data
            as mean of all other extreme events in the series
            with index being the middle point of corresponding interval.
            Not recommended for fitting: the filled values shrink the
            fitted spread and confidence intervals and bias return
            values low.
    min_last_block : float, optional
        Minimum data availability ratio (0 to 1) in the last block
        for it to be used to extract extreme value from.
        This is used to discard last block when it is too short.
        If None (default), last block is always used.
    min_block_count : int, optional
        Minimum number of observations in a block
        for it to be used to extract extreme value from.
        Blocks with fewer observations are treated as empty,
        so the `errors` handling applies to them and they are counted
        in NoDataBlockWarning. Set it from the known sampling rate,
        e.g. 300 for daily data and annual blocks.
        If None (default), any block with at least one observation is used.

    Returns
    -------
    extremes : pandas.Series
        Time series of extreme events.

    """
    logger.debug(
        "collecting block maxima extreme events using extremes_type=%s, "
        "block_size=%s, errors=%s",
        extremes_type,
        block_size,
        errors,
    )

    if extremes_type not in ["high", "low"]:
        raise ValueError(
            f"invalid value in '{extremes_type}' for the 'extremes_type' argument"
        )

    if errors not in ["raise", "ignore", "coerce"]:
        raise ValueError(f"invalid value in '{errors}' for the 'errors' argument")

    if min_block_count is None:
        min_block_count = 1
    elif min_block_count < 1:
        raise ValueError(
            f"'min_block_count' must be a positive integer, not {min_block_count}"
        )

    # Get extreme value extraction function (used by the non-chronological
    # fallback path; the fast path uses np.argmax/argmin with the same
    # first-occurrence tie-breaking as Series.idxmax/idxmin).
    if extremes_type == "high":
        extremes_func = pd.Series.idxmax
    else:
        extremes_func = pd.Series.idxmin

    # Parse the 'block_size' argument
    if not isinstance(block_size, pd.Timedelta):
        if isinstance(block_size, str):
            block_size = pd.to_timedelta(block_size)
        else:
            raise TypeError(
                f"invalid type in {type(block_size).__name__} "
                f"for the 'block_size' argument"
            )

    # Prepare date-time intervals. Blocks always start at the first timestamp
    # of the record, exactly as in the original implementation.
    periods = int((ts.index.max() - ts.index.min()) / block_size) + 1
    date_time_intervals = pd.interval_range(
        start=ts.index[0],
        freq=block_size,
        periods=periods,
        closed="left",
    )

    # Check last block duration before collecting extremes,
    # so that a discarded last block is never checked against `min_block_count`
    if min_last_block is not None:
        ratio = (ts.index.max() - date_time_intervals[-1].left) / block_size
        if ratio < min_last_block:
            logger.debug(
                "discarded last block with data availability ratio of %s",
                ratio,
            )
            date_time_intervals = date_time_intervals[:-1]

    # Fast path: a chronologically ordered, NaN-free index lets us locate each
    # half-open block [left, right) with two searchsorted calls over the
    # integer nanosecond timeline and reduce every block in one vectorized
    # pass. This is O(n + n_blocks) instead of O(n_blocks * n) boolean masks.
    # Anything else keeps the original per-block pandas slicing semantics.
    use_vectorized = ts.index.is_monotonic_increasing and not bool(
        pd.isna(np.asarray(ts.values)).any()
    )
    if use_vectorized:
        time_ns = _index_to_nanoseconds(ts.index)
        block_left_ns = np.array(
            [interval.left.value for interval in date_time_intervals],
            dtype=np.int64,
        )
        block_right_ns = np.array(
            [interval.right.value for interval in date_time_intervals],
            dtype=np.int64,
        )
        block_row_starts = np.searchsorted(time_ns, block_left_ns, side="left")
        block_row_ends = np.searchsorted(time_ns, block_right_ns, side="left")
        values = np.asarray(ts.values)
    else:
        block_row_starts = None
        block_row_ends = None
        values = None

    # Collect extreme events
    empty_intervals = 0
    extreme_indices, extreme_values = [], []
    for block_number, interval in enumerate(date_time_intervals):
        if use_vectorized:
            row_start = int(block_row_starts[block_number])
            row_end = int(block_row_ends[block_number])
            n_observations = row_end - row_start
        else:
            ts_slice = ts.loc[(ts.index >= interval.left) & (ts.index < interval.right)]
            n_observations = len(ts_slice)

        if n_observations >= min_block_count:
            if use_vectorized:
                block_values = values[row_start:row_end]
                if extremes_type == "high":
                    event_row = row_start + int(np.argmax(block_values))
                else:
                    event_row = row_start + int(np.argmin(block_values))
                # argmax/argmin keep the first occurrence of a tie, matching
                # pandas idxmax/idxmin on the chronologically ordered slice.
                extreme_indices.append(ts.index[event_row])
                extreme_values.append(values[event_row])
            else:
                extreme_indices.append(extremes_func(ts_slice))
                extreme_values.append(ts_slice.loc[extreme_indices[-1]])
        else:
            empty_intervals += 1
            if errors == "coerce":
                logger.debug(
                    "coerced no-data block in [%s ; %s)",
                    interval.left,
                    interval.right,
                )
                extreme_indices.append(interval.mid)
                extreme_values.append(np.nan)
            elif errors == "ignore":
                logger.debug(
                    "ignored no-data block in [%s ; %s)",
                    interval.left,
                    interval.right,
                )
            else:
                count_note = (
                    ""
                    if min_block_count == 1
                    else f" ({n_observations} observations, "
                    f"min_block_count={min_block_count})"
                )
                raise ValueError(
                    f"no data in block [{interval.left} ; {interval.right})"
                    f"{count_note}, "
                    f"fill gaps in the data "
                    f"or set the argument 'errors' to 'coerce' or 'ignore'"
                )

    if empty_intervals > 0:
        warnings.warn(
            message=(
                f"{empty_intervals} blocks contained no data"
                if min_block_count == 1
                else f"{empty_intervals} blocks contained fewer than "
                f"min_block_count={min_block_count} observations"
            ),
            category=NoDataBlockWarning,
        )

    logger.debug(
        "successfully collected %d extreme events, found %s no-data blocks",
        len(extreme_values),
        empty_intervals,
    )

    return pd.Series(
        data=extreme_values,
        index=pd.Index(data=extreme_indices, name=ts.index.name or "date-time"),
        dtype=np.float64,
        name=ts.name or "extreme values",
    ).fillna(np.nanmean(extreme_values))
