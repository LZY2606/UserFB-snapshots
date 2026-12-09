use std::fs;
use std::io;
use std::iter::repeat;
use std::str;

use csv;

use CliResult;
use config::{Config, Delimiter};
use select::{SelectColumns, Selection};
use util;

static USAGE: &'static str = "
Joins two sets of CSV data on the specified columns.

The default join operation is an 'inner' join. This corresponds to the
intersection of rows on the keys specified.

Joins are always done by ignoring leading and trailing whitespace. By default,
joins are done case sensitively, but this can be disabled with the --no-case
flag.

The columns arguments specify the columns to join for each input. Columns can
be referenced by name or index, starting at 1. Specify multiple columns by
separating them with a comma. Specify a range of columns with `-`. Both
columns1 and columns2 must specify exactly the same number of columns.
(See 'xsv select --help' for the full syntax.)

Usage:
    xsv join [options] <columns1> <input1> <columns2> <input2>
    xsv join --help

join options:
    --no-case              When set, joins are done case insensitively.
    --left                 Do a 'left outer' join. This returns all rows in
                           first CSV data set, including rows with no
                           corresponding row in the second data set. When no
                           corresponding row exists, it is padded out with
                           empty fields.
    --right                Do a 'right outer' join. This returns all rows in
                           second CSV data set, including rows with no
                           corresponding row in the first data set. When no
                           corresponding row exists, it is padded out with
                           empty fields. (This is the reverse of 'outer left'.)
    --full                 Do a 'full outer' join. This returns all rows in
                           both data sets with matching records joined. If
                           there is no match, the missing side will be padded
                           out with empty fields. (This is the combination of
                           'outer left' and 'outer right'.)
    --cross                USE WITH CAUTION.
                           This returns the cartesian product of the CSV
                           data sets given. The number of rows return is
                           equal to N * M, where N and M correspond to the
                           number of records in the given data sets, respectively.
    --nulls                When set, joins will work on empty fields.
                           Otherwise, empty fields are completely ignored.
                           (In fact, any row that has an empty field in the
                           key specified is ignored.)

Common options:
    -h, --help             Display this message
    -o, --output <file>    Write output to <file> instead of stdout.
    -n, --no-headers       When set, the first row will not be interpreted
                           as headers. (i.e., They are not searched, analyzed,
                           sliced, etc.)
    -d, --delimiter <arg>  The field delimiter for reading CSV data.
                           Must be a single character. (default: ,)
";

/// Sentinel marking an unset row link or an unoccupied hash table slot.
const NONE: u32 = ::std::u32::MAX;

#[derive(Deserialize)]
struct Args {
    arg_columns1: SelectColumns,
    arg_input1: String,
    arg_columns2: SelectColumns,
    arg_input2: String,
    flag_left: bool,
    flag_right: bool,
    flag_full: bool,
    flag_cross: bool,
    flag_output: Option<String>,
    flag_no_headers: bool,
    flag_no_case: bool,
    flag_nulls: bool,
    flag_delimiter: Option<Delimiter>,
}

pub fn run(argv: &[&str]) -> CliResult<()> {
    let args: Args = util::get_args(USAGE, argv)?;
    let mut state = args.new_io_state()?;
    match (
        args.flag_left,
        args.flag_right,
        args.flag_full,
        args.flag_cross,
    ) {
        (true, false, false, false) => {
            state.write_headers()?;
            state.outer_join(false)
        }
        (false, true, false, false) => {
            state.write_headers()?;
            state.outer_join(true)
        }
        (false, false, true, false) => {
            state.write_headers()?;
            state.full_outer_join()
        }
        (false, false, false, true) => {
            state.write_headers()?;
            state.cross_join()
        }
        (false, false, false, false) => {
            state.write_headers()?;
            state.inner_join()
        }
        _ => fail!("Please pick exactly one join operation.")
    }
}

struct IoState<R, W: io::Write> {
    wtr: csv::Writer<W>,
    rdr1: csv::Reader<R>,
    sel1: Selection,
    rdr2: csv::Reader<R>,
    sel2: Selection,
    no_headers: bool,
    casei: bool,
    nulls: bool,
}

impl<R: io::Read + io::Seek, W: io::Write> IoState<R, W> {
    fn write_headers(&mut self) -> CliResult<()> {
        if !self.no_headers {
            let mut headers = self.rdr1.byte_headers()?.clone();
            headers.extend(self.rdr2.byte_headers()?.iter());
            self.wtr.write_record(&headers)?;
        }
        Ok(())
    }

    fn inner_join(mut self) -> CliResult<()> {
        let catalog = Catalog::new(
            &mut self.rdr2, &self.sel2, self.casei, self.nulls)?;
        let mut key = KeyBuf::new();
        for row in self.rdr1.byte_records() {
            let row = row?;
            if !key.build(&self.sel1, &row, self.casei, self.nulls) {
                continue;
            }
            for rowi in catalog.lookup(&key) {
                let m = &catalog.meta[rowi as usize];
                let combined = row.iter().chain(catalog.row_fields(m));
                self.wtr.write_record(combined)?;
            }
        }
        Ok(())
    }

    fn outer_join(mut self, right: bool) -> CliResult<()> {
        if right {
            ::std::mem::swap(&mut self.rdr1, &mut self.rdr2);
            ::std::mem::swap(&mut self.sel1, &mut self.sel2);
        }

        let (_, pad2) = self.get_padding()?;
        let catalog = Catalog::new(
            &mut self.rdr2, &self.sel2, self.casei, self.nulls)?;
        let mut key = KeyBuf::new();
        for row in self.rdr1.byte_records() {
            let row = row?;
            let valid = key.build(&self.sel1, &row, self.casei, self.nulls);
            // An ineligible key (empty field without --nulls) can never be
            // present in the index, so skip the lookup entirely.
            let mut matches = if valid {
                catalog.lookup(&key)
            } else {
                MatchIter { catalog: &catalog, cur: NONE }
            };
            if matches.is_empty() {
                if right {
                    self.wtr.write_record(pad2.iter().chain(&row))?;
                } else {
                    self.wtr.write_record(row.iter().chain(&pad2))?;
                }
            } else {
                for rowi in &mut matches {
                    let m = &catalog.meta[rowi as usize];
                    if right {
                        self.wtr.write_record(
                            catalog.row_fields(m).chain(row.iter()))?;
                    } else {
                        self.wtr.write_record(
                            row.iter().chain(catalog.row_fields(m)))?;
                    }
                }
            }
        }
        Ok(())
    }

    fn full_outer_join(mut self) -> CliResult<()> {
        let (pad1, pad2) = self.get_padding()?;
        let catalog = Catalog::new(
            &mut self.rdr2, &self.sel2, self.casei, self.nulls)?;

        // Keep track of which rows we've written from rdr2.
        let mut matched: Vec<bool> =
            repeat(false).take(catalog.meta.len()).collect();
        let mut key = KeyBuf::new();
        for row1 in self.rdr1.byte_records() {
            let row1 = row1?;
            let valid = key.build(&self.sel1, &row1, self.casei, self.nulls);
            let mut matches = if valid {
                catalog.lookup(&key)
            } else {
                MatchIter { catalog: &catalog, cur: NONE }
            };
            if matches.is_empty() {
                self.wtr.write_record(row1.iter().chain(&pad2))?;
            } else {
                for rowi in &mut matches {
                    matched[rowi as usize] = true;
                    let m = &catalog.meta[rowi as usize];
                    self.wtr.write_record(
                        row1.iter().chain(catalog.row_fields(m)))?;
                }
            }
        }

        // OK, now write any row from rdr2 that didn't get joined with a row
        // from rdr1.
        for (i, m) in catalog.meta.iter().enumerate() {
            if !matched[i] {
                self.wtr.write_record(
                    pad1.iter().chain(catalog.row_fields(m)))?;
            }
        }
        Ok(())
    }

    fn cross_join(mut self) -> CliResult<()> {
        let mut pos = csv::Position::new();
        pos.set_byte(0);
        let mut row2 = csv::ByteRecord::new();
        for row1 in self.rdr1.byte_records() {
            let row1 = row1?;
            self.rdr2.seek(pos.clone())?;
            if self.rdr2.has_headers() {
                // Read and skip the header row, since CSV readers disable
                // the header skipping logic after being seeked.
                self.rdr2.read_byte_record(&mut row2)?;
            }
            while self.rdr2.read_byte_record(&mut row2)? {
                self.wtr.write_record(row1.iter().chain(&row2))?;
            }
        }
        Ok(())
    }

    fn get_padding(
        &mut self,
    ) -> CliResult<(csv::ByteRecord, csv::ByteRecord)> {
        let len1 = self.rdr1.byte_headers()?.len();
        let len2 = self.rdr2.byte_headers()?.len();
        Ok((
            repeat(b"").take(len1).collect(),
            repeat(b"").take(len2).collect(),
        ))
    }
}

impl Args {
    fn new_io_state(&self)
        -> CliResult<IoState<fs::File, Box<io::Write+'static>>> {
        let rconf1 = Config::new(&Some(self.arg_input1.clone()))
            .delimiter(self.flag_delimiter)
            .no_headers(self.flag_no_headers)
            .select(self.arg_columns1.clone());
        let rconf2 = Config::new(&Some(self.arg_input2.clone()))
            .delimiter(self.flag_delimiter)
            .no_headers(self.flag_no_headers)
            .select(self.arg_columns2.clone());

        let mut rdr1 = rconf1.reader_file()?;
        let mut rdr2 = rconf2.reader_file()?;
        let (sel1, sel2) = self.get_selections(
            &rconf1, &mut rdr1, &rconf2, &mut rdr2)?;
        Ok(IoState {
            wtr: Config::new(&self.flag_output).writer()?,
            rdr1: rdr1,
            sel1: sel1,
            rdr2: rdr2,
            sel2: sel2,
            no_headers: rconf1.no_headers,
            casei: self.flag_no_case,
            nulls: self.flag_nulls,
        })
    }

    fn get_selections<R: io::Read>(
        &self,
        rconf1: &Config, rdr1: &mut csv::Reader<R>,
        rconf2: &Config, rdr2: &mut csv::Reader<R>,
    ) -> CliResult<(Selection, Selection)> {
        let headers1 = rdr1.byte_headers()?;
        let headers2 = rdr2.byte_headers()?;
        let select1 = rconf1.selection(&*headers1)?;
        let select2 = rconf2.selection(&*headers2)?;
        if select1.len() != select2.len() {
            return fail!(format!(
                "Column selections must have the same number of columns, \
                 but found column selections with {} and {} columns.",
                select1.len(), select2.len()));
        }
        Ok((select1, select2))
    }
}

/// Metadata for one catalog (second input) record.
///
/// The record's bytes live contiguously in `Catalog::arena`. The arena
/// region is laid out as:
///
/// ```text
/// [end offset of each field, native-endian u32 absolute arena positions]
/// [raw field bytes, back to back]
/// [transformed join key region; see `write_key_region`]
/// ```
struct RowMeta {
    /// Arena offset of the field offset table (start of the row region).
    start: u32,
    /// Arena offset where the transformed key region begins. This is also
    /// one byte past the last raw field.
    key_start: u32,
    /// Index of the next catalog row sharing the same key, or `NONE`.
    next: u32,
    /// Number of fields in this row.
    nfields: u32,
    /// Whether the row's key is eligible for indexing under the `--nulls`
    /// rule. Ineligible rows are still materialized (for full outer joins)
    /// but never inserted into the hash table.
    indexed: bool,
}

/// A fully materialized copy of the join's second input.
///
/// Field bytes for every catalog row live in one contiguous arena, all
/// per-row metadata lives in one contiguous vector, and joined keys point
/// into the same arena. Neither key storage nor row lookups allocate after
/// construction, and lookups never touch the underlying reader or re-parse
/// CSV data.
struct Catalog {
    arena: Vec<u8>,
    meta: Vec<RowMeta>,
    map: KeyMap,
}

impl Catalog {
    fn new<R: io::Read + io::Seek>(
        rdr: &mut csv::Reader<R>,
        sel: &Selection,
        casei: bool,
        nulls: bool,
    ) -> CliResult<Catalog> {
        // Phase 1: materialize every row and its transformed key.
        let mut arena = Vec::new();
        let mut meta = Vec::new();
        let mut key = KeyBuf::new();
        let mut row = csv::ByteRecord::new();
        while rdr.read_byte_record(&mut row)? {
            let start = arena_u32(arena.len())?;

            // Field offset table: one absolute arena position per field.
            let table_bytes = row.len() * 4;
            arena.resize(arena.len() + table_bytes, 0u8);
            for (j, field) in row.iter().enumerate() {
                arena.extend_from_slice(field);
                let end = arena_u32(arena.len())?;
                let slot = start as usize + j * 4;
                arena[slot..slot + 4].copy_from_slice(&end.to_ne_bytes());
            }

            let indexed = key.build(sel, &row, casei, nulls);
            let key_start = arena_u32(arena.len())?;
            write_key_region(&mut arena, &key);

            meta.push(RowMeta {
                start: start,
                key_start: key_start,
                next: NONE,
                nfields: row.len() as u32,
                indexed: indexed,
            });
        }

        // Phase 2: build the hash table sized up front, so it never rehashes.
        if meta.len() > ::std::u32::MAX as usize - 1 {
            return fail!(
                "join input has too many records: the catalog exceeds \
                 the maximum supported number of rows.");
        }
        let mut map = KeyMap::with_capacity(meta.len());
        for row_index in 0..meta.len() as u32 {
            if !meta[row_index as usize].indexed {
                continue;
            }
            let key_start = meta[row_index as usize].key_start;
            match map.insert(key_start, row_index, &arena) {
                InsertOutcome::NewEntry => {}
                InsertOutcome::Duplicate(prev_tail) => {
                    meta[prev_tail as usize].next = row_index;
                }
            }
        }

        Ok(Catalog {
            arena: arena,
            meta: meta,
            map: map,
        })
    }
}

impl Catalog {
    /// Return the indices of every catalog row whose key equals `key`, in
    /// catalog (first appearance) order.
    fn lookup<'a>(&'a self, key: &KeyBuf) -> MatchIter<'a> {
        let head = if key.comps.len() == 1 {
            self.map.get_one(key.only_comp(), &self.arena)
        } else {
            self.map.get(key, &self.arena)
        };
        MatchIter {
            catalog: self,
            cur: head.unwrap_or(NONE),
        }
    }

    /// Iterate over the raw (untransformed) fields of a catalog row.
    fn row_fields<'a>(&'a self, m: &'a RowMeta) -> RowFields<'a> {
        RowFields {
            arena: &self.arena,
            meta: m,
            idx: 0,
            pos: m.start + m.nfields * 4,
        }
    }
}

struct MatchIter<'a> {
    catalog: &'a Catalog,
    cur: u32,
}

impl<'a> MatchIter<'a> {
    fn is_empty(&self) -> bool {
        self.cur == NONE
    }
}

impl<'a> Iterator for MatchIter<'a> {
    type Item = u32;

    fn next(&mut self) -> Option<u32> {
        if self.cur == NONE {
            return None;
        }
        let rowi = self.cur;
        self.cur = self.catalog.meta[rowi as usize].next;
        Some(rowi)
    }
}

struct RowFields<'a> {
    arena: &'a [u8],
    meta: &'a RowMeta,
    idx: u32,
    pos: u32,
}

impl<'a> Iterator for RowFields<'a> {
    type Item = &'a [u8];

    fn next(&mut self) -> Option<&'a [u8]> {
        if self.idx >= self.meta.nfields {
            return None;
        }
        let start = self.pos;
        let end = if self.idx + 1 == self.meta.nfields {
            self.meta.key_start
        } else {
            let table = self.meta.start as usize + self.idx as usize * 4;
            read_ne_u32(&self.arena[table..table + 4])
        };
        self.pos = end;
        self.idx += 1;
        Some(&self.arena[start as usize..end as usize])
    }
}

/// Append a self-describing key region to the arena:
///
/// ```text
/// [component count, native-endian u32]
/// [length of each component, native-endian u32]
/// [component bytes, back to back]
/// ```
///
/// Keeping the components separate (instead of concatenating) preserves the
/// exact equality semantics of comparing the old per-column `Vec<Vec<u8>>`
/// keys element by element. The arena is a purely in-memory structure that
/// never leaves the process, so native endianness is fine.
fn write_key_region(arena: &mut Vec<u8>, key: &KeyBuf) {
    arena.extend_from_slice(&(key.comps.len() as u32).to_ne_bytes());
    for &(_, len) in &key.comps {
        arena.extend_from_slice(&len.to_ne_bytes());
    }
    for &(start, len) in &key.comps {
        arena.extend_from_slice(
            &key.bytes[start as usize..(start + len) as usize]);
    }
}

/// Iterate over the components of a key region previously written by
/// `write_key_region`.
struct ArenaKeyComps<'a> {
    arena: &'a [u8],
    lens_off: u32,
    data_off: u32,
    n: u32,
    idx: u32,
    pos: u32,
}

impl<'a> ArenaKeyComps<'a> {
    fn new(arena: &'a [u8], key_start: u32) -> ArenaKeyComps<'a> {
        let n = read_ne_u32(
            &arena[key_start as usize..key_start as usize + 4]);
        ArenaKeyComps {
            arena: arena,
            lens_off: key_start + 4,
            data_off: key_start + 4 + n * 4,
            n: n,
            idx: 0,
            pos: 0,
        }
    }
}

impl<'a> Iterator for ArenaKeyComps<'a> {
    type Item = &'a [u8];

    fn next(&mut self) -> Option<&'a [u8]> {
        if self.idx >= self.n {
            return None;
        }
        let lslot = self.lens_off as usize + self.idx as usize * 4;
        let len = read_ne_u32(&self.arena[lslot..lslot + 4]);
        let start = self.data_off + self.pos;
        let comp = &self.arena[start as usize..(start + len) as usize];
        self.pos += len;
        self.idx += 1;
        Some(comp)
    }
}

/// A growable open-addressing hash table whose byte-slice keys live in the
/// catalog arena. The table stores only arena offsets and row indices, so it
/// performs no per-key allocation.
///
/// Each slot packs the head and tail of the duplicate-row chain in one u64:
/// the low 32 bits hold the head row index and the high 32 bits hold the
/// tail row index.
struct KeyMap {
    slots: Vec<Slot>,
    mask: u64,
    len: usize,
}

#[derive(Clone, Copy)]
struct Slot {
    /// Arena offset of the key region; `NONE` marks an unoccupied slot.
    key_start: u32,
    /// Packed head (low 32) and tail (high 32) row indices.
    value: u64,
}

enum InsertOutcome {
    NewEntry,
    /// The inserted row duplicates an existing key; this is the previous
    /// chain tail that must be linked to the new row.
    Duplicate(u32),
}

impl KeyMap {
    fn with_capacity(cap: usize) -> KeyMap {
        // Keep the load factor below 3/4.
        let wanted = ((cap as u64).saturating_mul(4) / 3) + 8;
        let size = ::std::cmp::max(8, wanted.next_power_of_two()) as usize;
        KeyMap {
            slots: vec![Slot { key_start: NONE, value: 0 }; size],
            mask: size as u64 - 1,
            len: 0,
        }
    }

    /// Return the head row index of the chain for the streamed `key`, if
    /// present.
    fn get(&self, key: &KeyBuf, arena: &[u8]) -> Option<u32> {
        let mut idx = key.hash() & self.mask;
        loop {
            let slot = self.slots[idx as usize];
            if slot.key_start == NONE {
                return None;
            }
            if arena_key_eq(arena, slot.key_start, key) {
                return Some(slot.value as u32);
            }
            idx = (idx + 1) & self.mask;
        }
    }

    /// Fast path for the common one-column key case: compares the sole
    /// component directly instead of building a component iterator.
    fn get_one(&self, comp: &[u8], arena: &[u8]) -> Option<u32> {
        let mut idx = hash_comps(1, ::std::iter::once(comp)) & self.mask;
        loop {
            let slot = self.slots[idx as usize];
            if slot.key_start == NONE {
                return None;
            }
            let ks = slot.key_start as usize;
            // A one-component region is [n=1][len][bytes ...].
            let len = read_ne_u32(&arena[ks + 4..ks + 8]) as usize;
            if len == comp.len()
                && arena[ks + 8..ks + 8 + len] == *comp
            {
                return Some(slot.value as u32);
            }
            idx = (idx + 1) & self.mask;
        }
    }

    /// Insert a catalog row whose key region is already in the arena,
    /// preserving first-appearance order within each duplicate chain.
    fn insert(
        &mut self,
        key_start: u32,
        row_index: u32,
        arena: &[u8],
    ) -> InsertOutcome {
        if (self.len as u64 + 1) * 4 > (self.slots.len() as u64) * 3 {
            self.grow(arena);
        }
        let hash = hash_arena_key(arena, key_start);
        let mut idx = hash & self.mask;
        loop {
            let slot = &mut self.slots[idx as usize];
            if slot.key_start == NONE {
                slot.key_start = key_start;
                slot.value = pack(row_index, row_index);
                self.len += 1;
                return InsertOutcome::NewEntry;
            }
            if arena_key_eq_arena(arena, slot.key_start, key_start) {
                let (head, tail) = unpack(slot.value);
                slot.value = pack(head, row_index);
                return InsertOutcome::Duplicate(tail);
            }
            idx = (idx + 1) & self.mask;
        }
    }

    fn grow(&mut self, arena: &[u8]) {
        let new_size = self.slots.len() * 2;
        let old = ::std::mem::replace(
            &mut self.slots,
            vec![Slot { key_start: NONE, value: 0 }; new_size]);
        self.mask = self.slots.len() as u64 - 1;
        self.len = 0;
        for slot in old {
            if slot.key_start == NONE {
                continue;
            }
            let hash = hash_arena_key(arena, slot.key_start);
            let mut idx = hash & self.mask;
            loop {
                let s = &mut self.slots[idx as usize];
                if s.key_start == NONE {
                    *s = slot;
                    self.len += 1;
                    break;
                }
                idx = (idx + 1) & self.mask;
            }
        }
    }
}

/// Component-wise equality between an arena-resident key and a streamed key.
fn arena_key_eq(arena: &[u8], arena_start: u32, key: &KeyBuf) -> bool {
    let stored = ArenaKeyComps::new(arena, arena_start);
    if stored.n as usize != key.comps.len() {
        return false;
    }
    stored.enumerate().all(|(i, a)| a == key.comp(i))
}

/// Component-wise equality between two arena-resident keys.
fn arena_key_eq_arena(
    arena: &[u8],
    a_start: u32,
    b_start: u32,
) -> bool {
    let a = ArenaKeyComps::new(arena, a_start);
    let b = ArenaKeyComps::new(arena, b_start);
    a.n == b.n && a.zip(b).all(|(x, y)| x == y)
}

/// Hash an arena-resident key the same way `KeyBuf::hash` hashes streamed
/// keys.
fn hash_arena_key(arena: &[u8], key_start: u32) -> u64 {
    let comps = ArenaKeyComps::new(arena, key_start);
    let n = comps.n;
    hash_comps(n, comps)
}

fn pack(head: u32, tail: u32) -> u64 {
    (head as u64) | ((tail as u64) << 32)
}

fn unpack(value: u64) -> (u32, u32) {
    (value as u32, (value >> 32) as u32)
}

fn read_ne_u32(bytes: &[u8]) -> u32 {
    let mut buf = [0u8; 4];
    buf.copy_from_slice(bytes);
    u32::from_ne_bytes(buf)
}

/// Convert an arena byte length to a u32 offset, failing loudly instead of
/// silently truncating if the materialized catalog ever exceeds 4 GiB.
fn arena_u32(len: usize) -> CliResult<u32> {
    if len > ::std::u32::MAX as usize {
        return fail!(
            "join input is too large: the materialized catalog exceeds \
             4 GiB, which is the maximum supported size.");
    }
    Ok(len as u32)
}

/// A reusable buffer holding the transformed key of a streamed row, split
/// into its component columns.
struct KeyBuf {
    bytes: Vec<u8>,
    /// (start, length) of each key component inside `bytes`.
    comps: Vec<(u32, u32)>,
}

impl KeyBuf {
    fn new() -> KeyBuf {
        KeyBuf {
            bytes: Vec::new(),
            comps: Vec::new(),
        }
    }

    /// Build the transformed key. Returns false when the row must be ignored
    /// because it contains an empty key field while `--nulls` is off.
    fn build(
        &mut self,
        sel: &Selection,
        row: &csv::ByteRecord,
        casei: bool,
        nulls: bool,
    ) -> bool {
        self.bytes.clear();
        self.comps.clear();
        let mut has_empty = false;
        for &i in sel.iter() {
            let start = self.bytes.len() as u32;
            transform_into(&mut self.bytes, &row[i], casei);
            let len = (self.bytes.len() as u32) - start;
            if len == 0 {
                has_empty = true;
            }
            self.comps.push((start, len));
        }
        nulls || !has_empty
    }

    fn comp(&self, i: usize) -> &[u8] {
        let (start, len) = self.comps[i];
        &self.bytes[start as usize..(start + len) as usize]
    }

    /// The single component of a one-column key.
    fn only_comp(&self) -> &[u8] {
        let (start, len) = self.comps[0];
        &self.bytes[start as usize..(start + len) as usize]
    }

    fn hash(&self) -> u64 {
        hash_comps(
            self.comps.len() as u32,
            (0..self.comps.len()).map(|i| self.comp(i)))
    }
}

/// FxHash-style mixing over key components, finished with MurmurHash3's
/// fmix64 avalanche step.
///
/// The component count and each component's length are mixed in, so
/// multi-column keys with ambiguous concatenations (e.g. `["ab", "c"]` vs
/// `["a", "bc"]`) stay distinct. The plain Fx multiply leaves the low bits
/// poorly mixed for same-prefix, equal-length structured keys (which made
/// linear probing collapse into long chains), so fmix64 is applied to spread
/// the entropy across all bits before masking. Collisions are still resolved
/// by exact component-wise comparison.
fn hash_comps<'a, I>(ncomp: u32, comps: I) -> u64
    where I: Iterator<Item = &'a [u8]>
{
    const K: u64 = 0x517c_c1b7_2722_0a95;
    let mut hash = (ncomp as u64).wrapping_mul(K);
    for comp in comps {
        hash = fx_mix(hash, comp);
        hash = (hash.rotate_left(5) ^ (comp.len() as u64))
                   .wrapping_mul(K);
    }
    fmix64(hash)
}

/// MurmurHash3's 64-bit finalizer: forces full avalanche so the low bits are
/// usable for table indexing.
fn fmix64(mut h: u64) -> u64 {
    h ^= h >> 33;
    h = h.wrapping_mul(0xff51_afd7_ed55_8ccd);
    h ^= h >> 33;
    h = h.wrapping_mul(0xc4ce_b9fe_1a85_ec53);
    h ^= h >> 33;
    h
}

fn fx_mix(mut hash: u64, bytes: &[u8]) -> u64 {
    const K: u64 = 0x517c_c1b7_2722_0a95;
    let (chunks, tail) = bytes.split_at(bytes.len() / 8 * 8);
    for chunk in chunks.chunks(8) {
        let mut buf = [0u8; 8];
        buf.copy_from_slice(chunk);
        let n = u64::from_ne_bytes(buf);
        hash = hash.rotate_left(5) ^ n;
        hash = hash.wrapping_mul(K);
    }
    if !tail.is_empty() {
        let mut n = 0u64;
        for (i, &b) in tail.iter().enumerate() {
            n |= (b as u64) << (8 * i);
        }
        hash = hash.rotate_left(5) ^ n;
        hash = hash.wrapping_mul(K);
    }
    hash
}

/// Append the transformed form of `bs` to `out`, reusing the destination's
/// allocation so streamed rows do not allocate a new `Vec` per key field:
///
/// * non-UTF-8 bytes are copied verbatim,
/// * otherwise leading/trailing whitespace is trimmed,
/// * with `--no-case`, each `char` is replaced by the first character of its
///   lowercase expansion (matching the historical
///   `c.to_lowercase().next().unwrap()` behavior).
fn transform_into(out: &mut Vec<u8>, bs: &[u8], casei: bool) {
    match str::from_utf8(bs) {
        Err(_) => out.extend_from_slice(bs),
        Ok(s) => {
            let s = s.trim();
            if !casei {
                out.extend_from_slice(s.as_bytes());
            } else {
                for c in s.chars() {
                    let lower = c.to_lowercase().next().unwrap();
                    let mut buf = [0u8; 4];
                    out.extend_from_slice(lower.encode_utf8(&mut buf).as_bytes());
                }
            }
        }
    }
}

