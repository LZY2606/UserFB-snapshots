//! Incremental relayout regression tests for the chat-client workloads from the task:
//!
//! - a 1000-message bubble list (bubbles capped at 80% of the list width, own messages
//!   right-aligned),
//! - a fixed-height scrollable 600-message panel with over-long messages capped at 40% of the
//!   panel height,
//! - a fixed-width sidebar beside a 600-message list.
//!
//! Each scenario performs 40 single-message edits (with an initial layout already warm) and
//! asserts that the total number of measure-callback invocations stays within the task budget,
//! and that after every edit the incrementally laid-out tree matches a tree rebuilt from scratch
//! with the same content to within 0.01 px.
use taffy::prelude::*;
use taffy::{Overflow, Point};

#[derive(Clone, Copy, Debug)]
struct Text {
    chars: usize,
}

/// Deterministic crude monospace measurer (7px glyphs, 15px lines, words of at most 6 chars).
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

type ChatTree = TaffyTree<Text>;

struct ChatHarness {
    tree: ChatTree,
    /// Node ids indexed by model position, paired with a freshly built harness.
    nodes: Vec<NodeId>,
    /// Editable text leaf ids, aligned with the message model.
    texts: Vec<NodeId>,
}

impl ChatHarness {
    fn layout(&mut self, avail: Size<AvailableSpace>, calls: &mut u64) {
        let root = *self.nodes.last().unwrap();
        self.tree
            .compute_layout_with_measure(root, avail, |inputs, _id, ctx, style| {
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
            })
            .unwrap();
    }
}

/// xorshift64 RNG with the same seed/sequence as `examples/chat_relayout.rs`.
struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        let mut s = self.0;
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        self.0 = s;
        s
    }
}

fn assert_matches_fresh(live: &ChatHarness, fresh: &ChatHarness, context: &str) {
    assert_eq!(live.nodes.len(), fresh.nodes.len(), "{context}: node count differs");
    for (i, (&x, &y)) in live.nodes.iter().zip(fresh.nodes.iter()).enumerate() {
        let a = live.tree.unrounded_layout(x);
        let b = fresh.tree.unrounded_layout(y);
        let close = |p: f32, q: f32| (p - q).abs() <= 0.01;
        assert!(
            close(a.location.x, b.location.x)
                && close(a.location.y, b.location.y)
                && close(a.size.width, b.size.width)
                && close(a.size.height, b.size.height),
            "{context} node #{i}: incremental {}x{} @({:.3},{:.3}) vs fresh {}x{} @({:.3},{:.3})",
            a.size.width,
            a.size.height,
            a.location.x,
            a.location.y,
            b.size.width,
            b.size.height,
            b.location.x,
            b.location.y
        );
    }
}

fn bubble_style(mine: bool) -> Style {
    let mut s = Style {
        max_size: Size { width: percent(0.8), height: auto() },
        padding: Rect { left: percent(0.02), right: percent(0.02), top: length(4.0), bottom: length(4.0) },
        ..Default::default()
    };
    s.align_self = Some(if mine { AlignSelf::END } else { AlignSelf::START });
    s
}

fn build_bubbles(model: &[usize]) -> ChatHarness {
    let mut tree = ChatTree::new();
    let mut nodes = Vec::new();
    let mut texts = Vec::new();
    let mut items = Vec::new();
    for (i, &chars) in model.iter().enumerate() {
        let leaf = tree.new_leaf_with_context(bubble_style(i % 3 == 2), Text { chars }).unwrap();
        nodes.push(leaf);
        texts.push(leaf);
        items.push(leaf);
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
    ChatHarness { tree, nodes, texts }
}

fn build_panel(model: &[usize]) -> ChatHarness {
    let mut tree = ChatTree::new();
    let mut nodes = Vec::new();
    let mut texts = Vec::new();
    let mut items = Vec::new();
    for &chars in model {
        let text = tree.new_leaf_with_context(Style::default(), Text { chars }).unwrap();
        // Over-long messages are folded to 40% of the fixed panel height.
        let wrap = tree
            .new_with_children(
                Style {
                    display: Display::Block,
                    max_size: Size { width: auto(), height: percent(0.4) },
                    overflow: Point { x: Overflow::Hidden, y: Overflow::Hidden },
                    padding: Rect { top: length(2.0), bottom: length(2.0), ..Rect::zero() },
                    ..Default::default()
                },
                &[text],
            )
            .unwrap();
        nodes.extend([wrap, text]);
        texts.push(text);
        items.push(wrap);
    }
    let panel = tree
        .new_with_children(
            Style {
                display: Display::Flex,
                flex_direction: FlexDirection::Column,
                size: Size { width: length(720.0), height: length(480.0) },
                overflow: Point { x: Overflow::Visible, y: Overflow::Scroll },
                padding: Rect::length(4.0),
                gap: Size { width: length(0.0), height: length(6.0) },
                ..Default::default()
            },
            &items,
        )
        .unwrap();
    nodes.push(panel);
    ChatHarness { tree, nodes, texts }
}

fn build_sidebar_list(model: &[usize]) -> ChatHarness {
    let mut tree = ChatTree::new();
    let mut nodes = Vec::new();
    let mut texts = Vec::new();

    let mut side_items = Vec::new();
    for i in 0..30 {
        let row = tree
            .new_leaf_with_context(
                Style {
                    size: Size { width: auto(), height: length(28.0) },
                    margin: Rect { bottom: length(4.0), ..Rect::zero() },
                    ..Default::default()
                },
                Text { chars: 4 + (i % 20) },
            )
            .unwrap();
        nodes.push(row);
        side_items.push(row);
    }
    let sidebar = tree
        .new_with_children(
            Style {
                display: Display::Flex,
                flex_direction: FlexDirection::Column,
                size: Size { width: length(220.0), height: auto() },
                padding: Rect::length(8.0),
                ..Default::default()
            },
            &side_items,
        )
        .unwrap();
    nodes.push(sidebar);

    let mut list_items = Vec::new();
    for (i, &chars) in model.iter().enumerate() {
        let leaf = tree.new_leaf_with_context(bubble_style(i % 3 == 2), Text { chars }).unwrap();
        nodes.push(leaf);
        texts.push(leaf);
        list_items.push(leaf);
    }
    let list = tree
        .new_with_children(
            Style {
                display: Display::Flex,
                flex_direction: FlexDirection::Column,
                flex_grow: 1.0,
                min_size: Size { width: length(0.0), height: auto() },
                padding: Rect::length(8.0),
                gap: Size { width: length(0.0), height: length(4.0) },
                ..Default::default()
            },
            &list_items,
        )
        .unwrap();
    nodes.push(list);

    let root = tree
        .new_with_children(
            Style {
                display: Display::Flex,
                flex_direction: FlexDirection::Row,
                size: Size { width: length(900.0), height: auto() },
                ..Default::default()
            },
            &[sidebar, list],
        )
        .unwrap();
    nodes.push(root);
    ChatHarness { tree, nodes, texts }
}

/// Run `edits` single-message edits against a freshly built (and initially laid-out) list.
/// Returns the total measure-callback count across the edit relayouts.
fn run_edit_sequence(
    name: &str,
    mut model: Vec<usize>,
    build: impl Fn(&[usize]) -> ChatHarness,
    avail: Size<AvailableSpace>,
    edits: usize,
) -> u64 {
    let mut live = build(&model);
    let mut warmup = 0;
    live.layout(avail, &mut warmup);

    let mut rng = Rng(0x2545_F491_4F6C_DD1D);
    let mut total = 0;
    for edit in 0..edits {
        let state = rng.next();
        let target = (state % live.texts.len() as u64) as usize;
        let chars = 15 + (state >> 20) as usize % 240;
        live.tree.set_node_context(live.texts[target], Some(Text { chars })).unwrap();
        model[target] = chars;

        let mut calls = 0;
        live.layout(avail, &mut calls);
        total += calls;

        let mut fresh = build(&model);
        let mut fresh_calls = 0;
        fresh.layout(avail, &mut fresh_calls);
        assert_matches_fresh(&live, &fresh, &format!("{name} edit {edit}"));
    }
    total
}

#[test]
fn chat_lists_meet_measure_budgets_and_match_fresh_builds() {
    let edits = 40;

    // Requirement 2: the 1000-bubble list and the 600-message collapsed panel together must
    // stay under 600 measure callbacks for 40 edits each.
    let model_a: Vec<usize> = (0..1000).map(|i| 15 + (i * 53) % 240).collect();
    let calls_a = run_edit_sequence(
        "bubbles-1000",
        model_a,
        build_bubbles,
        Size { width: AvailableSpace::Definite(720.0), height: AvailableSpace::MaxContent },
        edits,
    );

    let model_b: Vec<usize> =
        (0..600).map(|i| if i % 5 == 0 { 400 + (i * 97) % 1600 } else { 15 + (i * 53) % 200 }).collect();
    let calls_b = run_edit_sequence(
        "panel-600",
        model_b,
        build_panel,
        Size { width: AvailableSpace::Definite(720.0), height: AvailableSpace::Definite(480.0) },
        edits,
    );

    assert!(calls_a + calls_b <= 600, "A+B used {} calls (A={calls_a}, B={calls_b})", calls_a + calls_b);

    // Requirement 3: fixed sidebar + 600-message list, 40 edits, <= 600 callbacks.
    let model_c: Vec<usize> = (0..600).map(|i| 15 + (i * 53) % 240).collect();
    let calls_c = run_edit_sequence(
        "sidebar-list-600",
        model_c,
        build_sidebar_list,
        Size { width: AvailableSpace::Definite(900.0), height: AvailableSpace::MaxContent },
        edits,
    );
    assert!(calls_c <= 600, "sidebar+list used {calls_c} calls");
}

/// The exact link-preview card pattern from the production report: a Block card with a fixed
/// aspect ratio and `max-height: 40%` of its message (column flex group) height. Editing the
/// caption grows the group; the card must re-resolve against the new group height and match a
/// from-scratch build (the stale incremental result was 18 px wide vs 22.5 px fresh).
#[test]
fn link_preview_card_percentage_height_is_stable_after_edit() {
    let width = 720.0;
    let avail = Size { width: AvailableSpace::Definite(width), height: AvailableSpace::MaxContent };

    let build = |caption_chars: usize| -> ChatHarness {
        let mut tree = ChatTree::new();
        let mut nodes = Vec::new();

        let caption = tree.new_leaf_with_context(Style::default(), Text { chars: caption_chars }).unwrap();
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
                Style { flex_direction: FlexDirection::Column, align_items: AlignItems::START, ..Default::default() },
                &[caption, card],
            )
            .unwrap();
        let root = tree
            .new_with_children(
                Style {
                    flex_direction: FlexDirection::Column,
                    padding: Rect::length(8.0),
                    gap: Size { width: length(0.0), height: length(4.0) },
                    ..Default::default()
                },
                &[group],
            )
            .unwrap();
        nodes.extend([group, caption, card, title, root]);
        ChatHarness { tree, nodes, texts: vec![caption] }
    };

    // Initial state: caption 47 chars -> group 30 tall -> card 18x15 (40% cap = 12 * 1.5).
    let mut live = build(47);
    let mut calls = 0;
    live.layout(avail, &mut calls);
    let card_id = live.nodes[2];
    let initial_card = live.tree.unrounded_layout(card_id);
    assert!((initial_card.size.width - 18.0).abs() < 0.01, "initial card width {}", initial_card.size.width);

    // Edit the caption to 246 chars (the edit-5 target state from chat_relayout).
    live.tree.set_node_context(live.texts[0], Some(Text { chars: 246 })).unwrap();
    let mut edit_calls = 0;
    live.layout(avail, &mut edit_calls);
    let live_card = live.tree.unrounded_layout(card_id);
    assert!(
        (live_card.size.width - 22.5).abs() <= 0.01,
        "incremental card width {} (expected 22.5)",
        live_card.size.width
    );

    // Must agree with a tree built from scratch with the edited content.
    let mut fresh = build(246);
    let mut fresh_calls = 0;
    fresh.layout(avail, &mut fresh_calls);
    assert_matches_fresh(&live, &fresh, "link-preview-card");

    // Only the edited caption's own measurements may run (a handful of passes), not the card/title.
    assert!(edit_calls <= 8, "card edit triggered {edit_calls} measure callbacks");
}
