//! 回放一批 BER 报文：统计解出的元素数与第一个对象后剩余的字节数。
//!
//! 用法: ber_replay <文件>... [--repeat N]
use der_parser::ber::*;
use std::env;

fn count(o: &BerObject) -> usize {
    1 + match &o.content {
        BerObjectContent::Sequence(v) | BerObjectContent::Set(v) => v.iter().map(count).sum(),
        _ => 0,
    }
}

fn main() {
    let mut files = Vec::new();
    let mut repeat = 1usize;
    let mut args = env::args().skip(1);
    while let Some(a) = args.next() {
        if a == "--repeat" {
            repeat = args.next().and_then(|s| s.parse().ok()).unwrap_or(1);
        } else {
            files.push(a);
        }
    }
    for f in files {
        let data = std::fs::read(&f).expect("read");
        let mut line = String::new();
        for _ in 0..repeat {
            line = match parse_ber(&data) {
                Ok((rem, obj)) => format!(
                    "{:<36} {:>7} bytes  elements={:<6} trailing={}",
                    f,
                    data.len(),
                    count(&obj),
                    rem.len()
                ),
                Err(e) => format!("{:<36} {:>7} bytes  error={:?}", f, data.len(), e),
            };
        }
        println!("{}", line);
    }
}
