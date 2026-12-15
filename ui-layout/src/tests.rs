// SPDX-License-Identifier: MIT

use super::*;

fn close(actual: f32, expected: f32) {
    assert!((actual - expected).abs() < 0.001, "{actual} != {expected}");
}

fn placement(layout: &DomiroUiLayout, node: Handle, x: f32, y: f32, w: f32, h: f32) {
    let b = layout.get_box(node).unwrap();
    close(b.x, x);
    close(b.y, y);
    close(b.width, w);
    close(b.height, h);
}

#[test]
fn compose_row_widths_across_visibility_and_unmount() {
    let mut layout = DomiroUiLayout::new().unwrap();
    layout.set_style(ROOT, DomiroUiLayoutStyle {
        direction: ROW,
        gap: 8.0,
        ..Default::default()
    }).unwrap();
    let mut attachment_style = DomiroUiLayoutStyle {
        width: 40.0,
        height: 32.0,
        shrink: 0.0,
        ..Default::default()
    };
    let attachment = layout.append(ROOT, attachment_style).unwrap();
    let icon = layout.append(attachment, DomiroUiLayoutStyle { height: 16.0, ..Default::default() }).unwrap();
    let input = layout.append(ROOT, DomiroUiLayoutStyle {
        height: 32.0, grow: 1.0, ..Default::default()
    }).unwrap();
    let send = layout.append(ROOT, DomiroUiLayoutStyle {
        width: 64.0, height: 32.0, shrink: 0.0, ..Default::default()
    }).unwrap();

    layout.compute(360.0, 48.0).unwrap();
    placement(&layout, ROOT, 0.0, 0.0, 360.0, 48.0);
    placement(&layout, attachment, 0.0, 8.0, 40.0, 32.0);
    placement(&layout, input, 48.0, 8.0, 240.0, 32.0);
    placement(&layout, send, 296.0, 8.0, 64.0, 32.0);

    attachment_style.visibility = HIDDEN;
    layout.set_style(attachment, attachment_style).unwrap();
    assert_eq!(layout.get_box(input).unwrap_err(), Status::NeedsCompute);
    layout.compute(360.0, 48.0).unwrap();
    placement(&layout, input, 48.0, 8.0, 240.0, 32.0);
    assert_eq!(layout.get_box(attachment).unwrap().visibility, HIDDEN);
    assert_eq!(layout.get_box(icon).unwrap().visibility, HIDDEN);
    assert_eq!(layout.get_box(input).unwrap().visibility, VISIBLE);

    attachment_style.visibility = COLLAPSED;
    layout.set_style(attachment, attachment_style).unwrap();
    layout.compute(360.0, 48.0).unwrap();
    placement(&layout, input, 0.0, 8.0, 288.0, 32.0);
    assert_eq!(layout.get_box(attachment).unwrap_err(), Status::NoBox);
    assert_eq!(layout.get_box(icon).unwrap_err(), Status::NoBox);

    attachment_style.visibility = VISIBLE;
    layout.set_style(attachment, attachment_style).unwrap();
    layout.compute(360.0, 48.0).unwrap();
    placement(&layout, input, 48.0, 8.0, 240.0, 32.0);
    assert_eq!(layout.get_box(icon).unwrap().visibility, VISIBLE);

    layout.remove(attachment).unwrap();
    layout.compute(360.0, 48.0).unwrap();
    placement(&layout, input, 0.0, 8.0, 288.0, 32.0);
    placement(&layout, send, 296.0, 8.0, 64.0, 32.0);
    assert_eq!(layout.get_box(attachment).unwrap_err(), Status::UnknownNode);
    assert_eq!(layout.get_box(icon).unwrap_err(), Status::UnknownNode);
    let replacement = layout.append(ROOT, attachment_style).unwrap();
    assert_ne!(replacement, attachment);
    assert_ne!(replacement, icon);
    layout.compute(360.0, 48.0).unwrap();
    placement(&layout, replacement, 320.0, 8.0, 40.0, 32.0);
}

#[test]
fn parent_relative_nested_boxes_follow_host_resize() {
    let mut layout = DomiroUiLayout::new().unwrap();
    layout.set_style(ROOT, DomiroUiLayoutStyle {
        width: 1.0, height: 2.0, min_width: 500.0, max_height: 10.0, gap: 6.0,
        ..Default::default()
    }).unwrap();
    let heading = layout.append(ROOT, DomiroUiLayoutStyle { height: 24.0, ..Default::default() }).unwrap();
    let row = layout.append(ROOT, DomiroUiLayoutStyle {
        direction: ROW, gap: 7.5, height: 50.0, grow: 1.0, ..Default::default()
    }).unwrap();
    let label = layout.append(row, DomiroUiLayoutStyle {
        width: 30.0, height: 18.0, shrink: 0.0, ..Default::default()
    }).unwrap();
    let column = layout.append(row, DomiroUiLayoutStyle {
        gap: 4.0, height: 40.0, grow: 1.0, ..Default::default()
    }).unwrap();
    let first = layout.append(column, DomiroUiLayoutStyle { height: 10.0, ..Default::default() }).unwrap();
    let second = layout.append(column, DomiroUiLayoutStyle { height: 12.0, ..Default::default() }).unwrap();

    layout.compute(200.0, 130.0).unwrap();
    placement(&layout, ROOT, 0.0, 0.0, 200.0, 130.0);
    placement(&layout, heading, 0.0, 0.0, 200.0, 24.0);
    placement(&layout, row, 0.0, 30.0, 200.0, 100.0);
    placement(&layout, label, 0.0, 41.0, 30.0, 18.0);
    placement(&layout, column, 37.5, 30.0, 162.5, 40.0);
    placement(&layout, first, 0.0, 0.0, 162.5, 10.0);
    placement(&layout, second, 0.0, 14.0, 162.5, 12.0);

    layout.compute(150.0, 110.0).unwrap();
    placement(&layout, row, 0.0, 30.0, 150.0, 80.0);
    placement(&layout, column, 37.5, 20.0, 112.5, 40.0);
    placement(&layout, second, 0.0, 14.0, 112.5, 12.0);
}

#[test]
fn rejected_updates_leave_committed_boxes_readable() {
    let mut layout = DomiroUiLayout::new().unwrap();
    assert_eq!(layout.get_box(ROOT).unwrap_err(), Status::NeedsCompute);
    layout.compute(100.0, 40.0).unwrap();
    assert_eq!(layout.compute(f32::INFINITY, 40.0), Err(Status::InvalidArgument));
    assert_eq!(layout.remove(ROOT), Err(Status::InvalidArgument));
    assert_eq!(layout.append(ROOT, DomiroUiLayoutStyle {
        gap: -1.0, ..Default::default()
    }), Err(Status::InvalidArgument));
    assert_eq!(layout.set_style(ROOT, DomiroUiLayoutStyle {
        visibility: 255, ..Default::default()
    }), Err(Status::InvalidArgument));
    placement(&layout, ROOT, 0.0, 0.0, 100.0, 40.0);
}
