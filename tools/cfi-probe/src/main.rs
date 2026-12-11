//! Small driver used by the symbolication service to sanity-check CFI input.
//!
//! Reads one `.cfiq` bundle (see README.md), walks every CIE/FDE, evaluates
//! every FDE's unwind table and resolves the queried addresses.  One record is
//! printed per line on stdout; the number of CIE fetches is printed on stderr.

use std::cell::Cell;
use std::env;
use std::fs;
use std::process;

use gimli::{
    BaseAddresses, CieOrFde, CommonInformationEntry, DebugFrame, EhFrame, EhFrameHdr,
    EndianSlice, Error, Register, RunTimeEndian, UnwindContext, UnwindOffset, UnwindSection,
    UnwindTableRow,
};

type R<'a> = EndianSlice<'a, RunTimeEndian>;

const MAX_ENTRIES: usize = 4096;
const MAX_ROWS: usize = 4096;
const FLAG_QUIET: u8 = 1;

thread_local! {
    static CIE_FETCHES: Cell<u64> = const { Cell::new(0) };
}

struct Bundle {
    kind: u8,
    address_size: u8,
    endian: RunTimeEndian,
    flags: u8,
    bases: BaseAddresses,
    fail_cie: u64,
    queries: Vec<u64>,
    frame: Vec<u8>,
    hdr: Vec<u8>,
}

fn take<'a>(buf: &'a [u8], pos: &mut usize, n: usize) -> Option<&'a [u8]> {
    let end = pos.checked_add(n)?;
    let s = buf.get(*pos..end)?;
    *pos = end;
    Some(s)
}

fn u32le(buf: &[u8], pos: &mut usize) -> Option<u32> {
    Some(u32::from_le_bytes(take(buf, pos, 4)?.try_into().ok()?))
}

fn u64le(buf: &[u8], pos: &mut usize) -> Option<u64> {
    Some(u64::from_le_bytes(take(buf, pos, 8)?.try_into().ok()?))
}

fn parse_bundle(buf: &[u8]) -> Option<Bundle> {
    let mut p = 0;
    if take(buf, &mut p, 4)? != b"CFIQ" {
        return None;
    }
    let h = take(buf, &mut p, 4)?;
    let (kind, address_size, big, flags) = (h[0], h[1], h[2], h[3]);
    if kind > 2 || !(address_size == 4 || address_size == 8) {
        return None;
    }
    let eh_frame = u64le(buf, &mut p)?;
    let eh_frame_hdr = u64le(buf, &mut p)?;
    let text = u64le(buf, &mut p)?;
    let got = u64le(buf, &mut p)?;
    let fail_cie = u64le(buf, &mut p)?;
    let nq = u32le(buf, &mut p)? as usize;
    if nq > 1 << 20 {
        return None;
    }
    let mut queries = Vec::with_capacity(nq);
    for _ in 0..nq {
        queries.push(u64le(buf, &mut p)?);
    }
    let flen = u32le(buf, &mut p)? as usize;
    let frame = take(buf, &mut p, flen)?.to_vec();
    let hlen = u32le(buf, &mut p)? as usize;
    let hdr = take(buf, &mut p, hlen)?.to_vec();
    let bases = BaseAddresses::default()
        .set_eh_frame(eh_frame)
        .set_eh_frame_hdr(eh_frame_hdr)
        .set_text(text)
        .set_got(got);
    Some(Bundle {
        kind,
        address_size,
        endian: if big != 0 {
            RunTimeEndian::Big
        } else {
            RunTimeEndian::Little
        },
        flags,
        bases,
        fail_cie,
        queries,
        frame,
        hdr,
    })
}

fn fmt_row<T: gimli::ReaderOffset>(row: &UnwindTableRow<T>) -> String {
    let mut regs: Vec<(Register, String)> = row
        .registers()
        .map(|(r, rule)| (*r, format!("{:?}", rule)))
        .collect();
    regs.sort_by_key(|(r, _)| r.0);
    let regs: Vec<String> = regs
        .into_iter()
        .map(|(r, s)| format!("r{}={}", r.0, s))
        .collect();
    format!(
        "[{:#x}-{:#x} args={} cfa={:?} {}]",
        row.start_address(),
        row.end_address(),
        row.saved_args_size(),
        row.cfa(),
        regs.join(",")
    )
}

fn fmt_cie(cie: &CommonInformationEntry<R<'_>>) -> String {
    format!(
        "CIE off={:#x} ver={} aug={:?} caf={} daf={} ra={} asz={} len={:#x}",
        cie.offset(),
        cie.version(),
        cie.augmentation(),
        cie.code_alignment_factor(),
        cie.data_alignment_factor(),
        cie.return_address_register().0,
        cie.address_size(),
        cie.entry_len()
    )
}

fn get_cie<'a, S>(fail: u64) -> impl FnMut(&S, &BaseAddresses, S::Offset) -> gimli::Result<CommonInformationEntry<R<'a>>>
where
    S: UnwindSection<R<'a>>,
{
    move |section: &S, bases: &BaseAddresses, offset: S::Offset| {
        CIE_FETCHES.with(|c| c.set(c.get() + 1));
        let raw: usize = UnwindOffset::into(offset);
        if raw as u64 == fail {
            return Err(Error::NoEntryAtGivenOffset(raw as u64));
        }
        section.cie_from_offset(bases, offset)
    }
}

fn walk<'a, S>(section: &S, b: &Bundle, ctx: &mut UnwindContext<usize>, out: &mut Vec<String>)
where
    S: UnwindSection<R<'a>>,
{
    let mut entries = section.entries(&b.bases);
    let mut fdes = Vec::new();
    for i in 0..MAX_ENTRIES {
        match entries.next() {
            Ok(None) => break,
            Err(e) => {
                out.push(format!("ENT {} ERR {:?}", i, e));
                break;
            }
            Ok(Some(CieOrFde::Cie(cie))) => out.push(format!("ENT {} {}", i, fmt_cie(&cie))),
            Ok(Some(CieOrFde::Fde(partial))) => {
                let off = partial.offset();
                match partial.parse(get_cie::<S>(b.fail_cie)) {
                    Ok(fde) => {
                        out.push(format!(
                            "ENT {} FDE off={:#x} cie={:#x} start={:#x} len={:#x} lsda={:?} sig={}",
                            i,
                            off,
                            fde.cie().offset(),
                            fde.initial_address(),
                            fde.len(),
                            fde.lsda(),
                            fde.is_signal_trampoline()
                        ));
                        fdes.push(fde);
                    }
                    Err(e) => out.push(format!("ENT {} FDE off={:#x} ERR {:?}", i, off, e)),
                }
            }
        }
    }
    for fde in &fdes {
        let mut rows = Vec::new();
        let res = (|| -> gimli::Result<()> {
            let mut table = fde.rows(section, &b.bases, ctx)?;
            while let Some(row) = table.next_row()? {
                rows.push(fmt_row(row));
                if rows.len() >= MAX_ROWS {
                    break;
                }
            }
            Ok(())
        })();
        match res {
            Ok(()) => out.push(format!("ROWS {:#x} OK {}", fde.offset(), rows.join("|"))),
            Err(e) => out.push(format!("ROWS {:#x} ERR {:?}", fde.offset(), e)),
        }
    }
}

fn query<'a, S>(section: &S, b: &Bundle, ctx: &mut UnwindContext<usize>, out: &mut Vec<String>)
where
    S: UnwindSection<R<'a>>,
{
    for (i, &addr) in b.queries.iter().enumerate() {
        match section.unwind_info_for_address(&b.bases, ctx, addr, get_cie::<S>(b.fail_cie)) {
            Ok(row) => out.push(format!("Q {} {:#x} OK {}", i, addr, fmt_row(row))),
            Err(e) => out.push(format!("Q {} {:#x} ERR {:?}", i, addr, e)),
        }
    }
}

fn run(b: &Bundle) -> Vec<String> {
    let mut out = Vec::new();
    let mut ctx = Box::new(UnwindContext::new());
    let quiet = b.flags & FLAG_QUIET != 0;
    match b.kind {
        0 => {
            let mut s = DebugFrame::new(&b.frame, b.endian);
            s.set_address_size(b.address_size);
            if !quiet {
                walk(&s, b, &mut ctx, &mut out);
            }
            query(&s, b, &mut ctx, &mut out);
        }
        _ => {
            let mut s = EhFrame::new(&b.frame, b.endian);
            s.set_address_size(b.address_size);
            if !quiet {
                walk(&s, b, &mut ctx, &mut out);
            }
            query(&s, b, &mut ctx, &mut out);
            if b.kind == 2 {
                let hdr = EhFrameHdr::new(&b.hdr, b.endian);
                match hdr.parse(&b.bases, b.address_size) {
                    Err(e) => out.push(format!("HDR ERR {:?}", e)),
                    Ok(parsed) => {
                        out.push(format!(
                            "HDR OK ptr={:?} count={}",
                            parsed.eh_frame_ptr(),
                            parsed.table().is_some()
                        ));
                        if let Some(table) = parsed.table() {
                            for (i, &addr) in b.queries.iter().enumerate() {
                                match table.unwind_info_for_address(
                                    &s,
                                    &b.bases,
                                    &mut ctx,
                                    addr,
                                    get_cie::<EhFrame<R<'_>>>(b.fail_cie),
                                ) {
                                    Ok(row) => out.push(format!(
                                        "QH {} {:#x} OK {}",
                                        i,
                                        addr,
                                        fmt_row(row)
                                    )),
                                    Err(e) => {
                                        out.push(format!("QH {} {:#x} ERR {:?}", i, addr, e))
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    out
}

fn main() {
    let args: Vec<String> = env::args().collect();
    if args.len() != 2 {
        eprintln!("usage: cfi-probe <bundle.cfiq>");
        process::exit(2);
    }
    let buf = match fs::read(&args[1]) {
        Ok(b) => b,
        Err(e) => {
            eprintln!("cannot read {}: {}", args[1], e);
            process::exit(2);
        }
    };
    let Some(bundle) = parse_bundle(&buf) else {
        eprintln!("not a valid .cfiq bundle");
        process::exit(2);
    };
    for line in run(&bundle) {
        println!("{}", line);
    }
    eprintln!("cie_fetches={}", CIE_FETCHES.with(|c| c.get()));
}
