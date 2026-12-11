//! Incremental re-layout of a chat transcript.
//!
//! Builds a message list (bubbles capped at 80% of the pane width, some right-aligned, some with an
//! image attachment), lays it out once, then edits message texts one at a time and re-runs layout after
//! every edit, the way an editor or chat client would. For each edit it reports how many times the
//! measure callback ran, and it checks the incrementally updated layout against a tree built from
//! scratch with the same content.
//!
//! Usage: cargo run --release --example chat_relayout [messages] [edits]

use taffy::prelude::*;

#[derive(Clone, Copy, Debug)]
struct Text {
    chars: usize,
}

/// A crude monospace text measurer (7px glyphs, 15px lines, words of at most 6 chars)
fn measure_text(known: Size<Option<f32>>, available: Size<AvailableSpace>, text: &Text) -> Size<f32> {
    let glyph = 7.0;
    let line = 15.0;
    let full = text.chars as f32 * glyph;
    let longest_word = glyph * 6.0_f32.min(text.chars as f32);
    let width = known.width.unwrap_or(match available.width {
        AvailableSpace::MinContent => longest_word,
        AvailableSpace::MaxContent => full,
        AvailableSpace::Definite(w) => full.min(w.max(longest_word)),
    });
    let per_line = (width / glyph).floor().max(1.0);
    let lines = (text.chars as f32 / per_line).ceil().max(1.0);
    Size { width, height: known.height.unwrap_or(lines * line) }
}

#[derive(Clone)]
enum Msg {
    Bubble { chars: usize, mine: bool },
    Attachment { caption: usize },
}

struct Built {
    tree: TaffyTree<Text>,
    root: NodeId,
    nodes: Vec<NodeId>,
    texts: Vec<NodeId>,
}

fn build(messages: &[Msg]) -> Built {
    let mut tree: TaffyTree<Text> = TaffyTree::new();
    let mut nodes = Vec::new();
    let mut texts = Vec::new();
    let mut items = Vec::new();
    for m in messages {
        match m {
            Msg::Bubble { chars, mine } => {
                let mut style = Style {
                    max_size: Size { width: percent(0.8), height: auto() },
                    padding: Rect { left: percent(0.02), right: percent(0.02), top: length(4.0), bottom: length(4.0) },
                    ..Default::default()
                };
                style.align_self = Some(if *mine { AlignSelf::END } else { AlignSelf::START });
                let leaf = tree.new_leaf_with_context(style, Text { chars: *chars }).unwrap();
                nodes.push(leaf);
                texts.push(leaf);
                items.push(leaf);
            }
            Msg::Attachment { caption } => {
                // a message with a link preview: the caption text above a preview card whose height is
                // capped relative to the message and whose width follows from its aspect ratio
                let text = tree.new_leaf_with_context(Style::default(), Text { chars: *caption }).unwrap();
                let title = tree.new_leaf_with_context(Style::default(), Text { chars: 70 }).unwrap();
                let card = tree
                    .new_with_children(
                        Style {
                            display: Display::Block,
                            aspect_ratio: Some(1.5),
                            max_size: Size { width: auto(), height: percent(0.4) },
                            ..Default::default()
                        },
                        &[title],
                    )
                    .unwrap();
                let group = tree
                    .new_with_children(
                        Style {
                            flex_direction: FlexDirection::Column,
                            align_items: AlignItems::START,
                            ..Default::default()
                        },
                        &[text, card],
                    )
                    .unwrap();
                nodes.extend([group, text, card, title]);
                texts.push(text);
                items.push(group);
            }
        }
    }
    let root = tree
        .new_with_children(
            Style {
                flex_direction: FlexDirection::Column,
                padding: Rect::length(8.0),
                gap: Size { width: length(0.0), height: length(4.0) },
                ..Default::default()
            },
            &items,
        )
        .unwrap();
    nodes.push(root);
    Built { tree, root, nodes, texts }
}

fn layout(b: &mut Built, width: f32, calls: &mut u64) {
    b.tree
        .compute_layout_with_measure(
            b.root,
            Size { width: AvailableSpace::Definite(width), height: AvailableSpace::MaxContent },
            |inputs, _id, ctx, style| {
                *calls += 1;
                taffy::compute_leaf_layout(
                    inputs,
                    style,
                    |_, _| 0.0,
                    |known, available| match &ctx {
                        Some(t) => measure_text(known, available, t),
                        None => Size::ZERO,
                    },
                )
            },
        )
        .unwrap();
}

fn first_difference(a: &Built, b: &Built) -> Option<String> {
    for (i, (&x, &y)) in a.nodes.iter().zip(b.nodes.iter()).enumerate() {
        let (lx, ly) = (a.tree.unrounded_layout(x), b.tree.unrounded_layout(y));
        let same = |p: f32, q: f32| (p - q).abs() <= 0.01;
        if !(same(lx.location.x, ly.location.x)
            && same(lx.location.y, ly.location.y)
            && same(lx.size.width, ly.size.width)
            && same(lx.size.height, ly.size.height))
        {
            return Some(format!(
                "node #{i}: incremental {}x{} at ({}, {}), from scratch {}x{} at ({}, {})",
                lx.size.width,
                lx.size.height,
                lx.location.x,
                lx.location.y,
                ly.size.width,
                ly.size.height,
                ly.location.x,
                ly.location.y
            ));
        }
    }
    None
}

fn main() {
    let args: Vec<usize> = std::env::args().skip(1).filter_map(|a| a.parse().ok()).collect();
    let count = args.first().copied().unwrap_or(1000);
    let edits = args.get(1).copied().unwrap_or(40);
    let width = 720.0;

    let mut messages: Vec<Msg> = (0..count)
        .map(|i| {
            if i % 25 == 7 {
                Msg::Attachment { caption: 20 + (i * 31) % 120 }
            } else {
                Msg::Bubble { chars: 15 + (i * 53) % 240, mine: i % 3 == 2 }
            }
        })
        .collect();

    let mut live = build(&messages);
    let mut calls = 0;
    layout(&mut live, width, &mut calls);
    println!("initial layout: {} messages, {} measure calls", count, calls);

    let mut state: u64 = 0x2545_F491_4F6C_DD1D;
    let mut total = 0;
    let mut stale = 0;
    for edit in 0..edits {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        let target = (state % live.texts.len() as u64) as usize;
        let chars = 15 + (state >> 20) as usize % 240;
        let node = live.texts[target];
        live.tree.set_node_context(node, Some(Text { chars })).unwrap();
        // keep the description in sync for the from-scratch comparison
        let mut seen = 0;
        for m in messages.iter_mut() {
            let slot = match m {
                Msg::Bubble { chars: c, .. } => c,
                Msg::Attachment { caption: c } => c,
            };
            if seen == target {
                *slot = chars;
                break;
            }
            seen += 1;
        }
        let mut c = 0;
        layout(&mut live, width, &mut c);
        total += c;
        let mut fresh = build(&messages);
        let mut ignored = 0;
        layout(&mut fresh, width, &mut ignored);
        if let Some(diff) = first_difference(&live, &fresh) {
            stale += 1;
            if stale <= 3 {
                println!("edit {edit}: layout differs from a from-scratch build: {diff}");
            }
        }
    }
    println!("{edits} edits: {total} measure calls in total ({:.1} per edit)", total as f64 / edits.max(1) as f64);
    println!("edits whose layout differs from a from-scratch build: {stale}");
}
