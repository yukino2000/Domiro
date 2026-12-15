// SPDX-License-Identifier: MIT

use std::collections::HashMap;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::ptr;
use taffy::prelude::*;

type Handle = u64;
const ROOT: Handle = 1;
const MAX_DEPTH: u8 = 64;
const COLUMN: u32 = 0;
const ROW: u32 = 1;
const VISIBLE: u32 = 0;
const HIDDEN: u32 = 1;
const COLLAPSED: u32 = 2;
const AUTO: f32 = -1.0;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(i32)]
enum Status {
    Ok = 0,
    InvalidArgument = 1,
    UnknownNode = 2,
    NeedsCompute = 3,
    NoBox = 4,
    Internal = 5,
}

type Result<T, E = Status> = std::result::Result<T, E>;

#[derive(Clone, Copy)]
#[repr(C)]
struct DomiroUiLayoutStyle {
    direction: u32,
    visibility: u32,
    width: f32,
    height: f32,
    min_width: f32,
    min_height: f32,
    max_width: f32,
    max_height: f32,
    gap: f32,
    grow: f32,
    shrink: f32,
    basis: f32,
}

impl Default for DomiroUiLayoutStyle {
    fn default() -> Self {
        Self {
            direction: COLUMN,
            visibility: VISIBLE,
            width: AUTO,
            height: AUTO,
            min_width: AUTO,
            min_height: AUTO,
            max_width: AUTO,
            max_height: AUTO,
            gap: 0.0,
            grow: 0.0,
            shrink: 1.0,
            basis: AUTO,
        }
    }
}

impl DomiroUiLayoutStyle {
    fn to_taffy(self) -> Result<Style> {
        let (flex_direction, align_items, gap) = match self.direction {
            COLUMN => (FlexDirection::Column, AlignItems::STRETCH, Size { width: length(0.0), height: length(self.gap) }),
            ROW => (FlexDirection::Row, AlignItems::CENTER, Size { width: length(self.gap), height: length(0.0) }),
            _ => return Err(Status::InvalidArgument),
        };
        let display = match self.visibility {
            VISIBLE | HIDDEN => Display::Flex,
            COLLAPSED => Display::None,
            _ => return Err(Status::InvalidArgument),
        };
        if ![self.gap, self.grow, self.shrink].into_iter().all(nonnegative)
            || ![self.width, self.height, self.min_width, self.min_height, self.max_width, self.max_height, self.basis]
                .into_iter()
                .all(|v| v == AUTO || nonnegative(v))
        {
            return Err(Status::InvalidArgument);
        }
        Ok(Style {
            display,
            flex_direction,
            align_items,
            gap,
            size: Size { width: dimension(self.width), height: dimension(self.height) },
            min_size: Size { width: dimension(self.min_width), height: dimension(self.min_height) },
            max_size: Size { width: dimension(self.max_width), height: dimension(self.max_height) },
            flex_grow: self.grow,
            flex_shrink: self.shrink,
            flex_basis: dimension(self.basis),
            ..Style::default()
        })
    }
}

fn nonnegative(value: f32) -> bool {
    value.is_finite() && value >= 0.0
}

fn dimension<T: TaffyAuto + FromLength>(value: f32) -> T {
    if value == AUTO { auto() } else { length(value) }
}

fn engine<T, E>(result: std::result::Result<T, E>) -> Result<T> {
    result.map_err(|_| Status::Internal)
}

fn size_root(style: &mut Style, viewport: Size<f32>) {
    style.size = Size { width: length(viewport.width), height: length(viewport.height) };
    style.min_size = Size { width: auto(), height: auto() };
    style.max_size = Size { width: auto(), height: auto() };
}

#[derive(Clone, Copy, Debug, Default)]
#[repr(C)]
struct DomiroUiLayoutBox {
    x: f32,
    y: f32,
    width: f32,
    height: f32,
    visibility: u32,
}

struct Node {
    handle: Handle,
    depth: u8,
    visibility: u32,
}

struct DomiroUiLayout {
    tree: TaffyTree<Node>,
    nodes: HashMap<Handle, NodeId>,
    next_handle: Handle,
    viewport: Option<Size<f32>>,
    ready: bool,
    poisoned: bool,
}

impl DomiroUiLayout {
    fn new() -> Result<Self> {
        let mut tree = TaffyTree::new();
        tree.disable_rounding();
        let root = engine(tree.new_leaf_with_context(
            DomiroUiLayoutStyle::default().to_taffy()?,
            Node { handle: ROOT, depth: 1, visibility: VISIBLE },
        ))?;
        Ok(Self {
            tree,
            nodes: HashMap::from([(ROOT, root)]),
            next_handle: ROOT + 1,
            viewport: None,
            ready: false,
            poisoned: false,
        })
    }

    fn id(&self, handle: Handle) -> Result<NodeId> {
        self.nodes.get(&handle).copied().ok_or(Status::UnknownNode)
    }

    fn metadata(&self, id: NodeId) -> Result<&Node> {
        self.tree.get_node_context(id).ok_or(Status::Internal)
    }

    fn append(&mut self, parent: Handle, style: DomiroUiLayoutStyle) -> Result<Handle> {
        let parent = self.id(parent)?;
        let depth = self.metadata(parent)?.depth;
        if depth >= MAX_DEPTH {
            return Err(Status::InvalidArgument);
        }
        let taffy_style = style.to_taffy()?;
        let handle = self.next_handle;
        let next_handle = handle.checked_add(1).ok_or(Status::Internal)?;
        let id = engine(self.tree.new_leaf_with_context(taffy_style, Node {
            handle,
            depth: depth + 1,
            visibility: style.visibility,
        }))?;
        engine(self.tree.add_child(parent, id))?;
        self.nodes.insert(handle, id);
        self.next_handle = next_handle;
        self.ready = false;
        Ok(handle)
    }

    fn set_style(&mut self, handle: Handle, style: DomiroUiLayoutStyle) -> Result<()> {
        let id = self.id(handle)?;
        let mut taffy_style = style.to_taffy()?;
        taffy_style.padding = engine(self.tree.style(id))?.padding;
        if handle == ROOT {
            if let Some(viewport) = self.viewport {
                size_root(&mut taffy_style, viewport);
            }
        }
        engine(self.tree.set_style(id, taffy_style))?;
        self.tree.get_node_context_mut(id).ok_or(Status::Internal)?.visibility = style.visibility;
        self.ready = false;
        Ok(())
    }

    fn set_padding(&mut self, handle: Handle, padding: f32) -> Result<()> {
        if !nonnegative(padding) {
            return Err(Status::InvalidArgument);
        }
        let id = self.id(handle)?;
        let mut style = engine(self.tree.style(id))?.clone();
        style.padding = Rect::length(padding);
        engine(self.tree.set_style(id, style))?;
        self.ready = false;
        Ok(())
    }

    fn remove(&mut self, handle: Handle) -> Result<()> {
        if handle == ROOT {
            return Err(Status::InvalidArgument);
        }
        let mut pending = vec![self.id(handle)?];
        while let Some(id) = pending.pop() {
            let handle = self.metadata(id)?.handle;
            pending.extend(self.tree.child_ids(id));
            engine(self.tree.remove(id))?;
            self.nodes.remove(&handle);
        }
        self.ready = false;
        Ok(())
    }

    fn compute(&mut self, width: f32, height: f32) -> Result<()> {
        if !nonnegative(width) || !nonnegative(height) {
            return Err(Status::InvalidArgument);
        }
        let viewport = Size { width, height };
        let root = self.id(ROOT)?;
        if self.viewport != Some(viewport) {
            let mut style = engine(self.tree.style(root))?.clone();
            size_root(&mut style, viewport);
            engine(self.tree.set_style(root, style))?;
            self.viewport = Some(viewport);
        } else if self.ready {
            return Ok(());
        }
        engine(self.tree.compute_layout(root, Size {
            width: AvailableSpace::Definite(width),
            height: AvailableSpace::Definite(height),
        }))?;
        self.ready = true;
        Ok(())
    }

    fn get_box(&self, handle: Handle) -> Result<DomiroUiLayoutBox> {
        let id = self.id(handle)?;
        if !self.ready {
            return Err(Status::NeedsCompute);
        }
        let mut visibility = VISIBLE;
        let mut ancestor = Some(id);
        while let Some(current) = ancestor {
            match self.metadata(current)?.visibility {
                COLLAPSED => return Err(Status::NoBox),
                HIDDEN => visibility = HIDDEN,
                _ => {}
            }
            ancestor = self.tree.parent(current);
        }
        let layout = engine(self.tree.layout(id))?;
        if ![layout.location.x, layout.location.y, layout.size.width, layout.size.height]
            .into_iter()
            .all(f32::is_finite)
        {
            return Err(Status::Internal);
        }
        Ok(DomiroUiLayoutBox {
            x: layout.location.x,
            y: layout.location.y,
            width: layout.size.width,
            height: layout.size.height,
            visibility,
        })
    }
}

// The header requires exclusive, serialized access and valid non-overlapping
// pointers. Check null pointers here; foreign allocation validity is the caller's.
unsafe fn with_layout(
    layout: *mut DomiroUiLayout,
    action: impl FnOnce(&mut DomiroUiLayout) -> Result<()>,
) -> Status {
    let Some(layout) = (unsafe { layout.as_mut() }) else {
        return Status::InvalidArgument;
    };
    if layout.poisoned {
        return Status::Internal;
    }
    match catch_unwind(AssertUnwindSafe(|| action(layout))) {
        Ok(Ok(())) => Status::Ok,
        Ok(Err(status)) if status != Status::Internal => status,
        _ => {
            layout.poisoned = true;
            Status::Internal
        }
    }
}

#[no_mangle]
unsafe extern "C" fn domiro_ui_layout_style_default(out: *mut DomiroUiLayoutStyle) -> Status {
    if out.is_null() {
        return Status::InvalidArgument;
    }
    unsafe { out.write(DomiroUiLayoutStyle::default()) };
    Status::Ok
}

#[no_mangle]
extern "C" fn domiro_ui_layout_create() -> *mut DomiroUiLayout {
    match catch_unwind(DomiroUiLayout::new) {
        Ok(Ok(layout)) => Box::into_raw(Box::new(layout)),
        _ => ptr::null_mut(),
    }
}

#[no_mangle]
unsafe extern "C" fn domiro_ui_layout_destroy(layout: *mut DomiroUiLayout) {
    if !layout.is_null() {
        drop(unsafe { Box::from_raw(layout) });
    }
}

#[no_mangle]
extern "C" fn domiro_ui_layout_root(layout: *const DomiroUiLayout) -> Handle {
    if layout.is_null() { 0 } else { ROOT }
}

#[no_mangle]
unsafe extern "C" fn domiro_ui_layout_append(
    layout: *mut DomiroUiLayout,
    parent: Handle,
    style: *const DomiroUiLayoutStyle,
    out: *mut Handle,
) -> Status {
    if out.is_null() {
        return Status::InvalidArgument;
    }
    unsafe {
        with_layout(layout, |layout| {
            let style = style.as_ref().copied().unwrap_or_default();
            out.write(layout.append(parent, style)?);
            Ok(())
        })
    }
}

#[no_mangle]
unsafe extern "C" fn domiro_ui_layout_set_style(
    layout: *mut DomiroUiLayout,
    node: Handle,
    style: *const DomiroUiLayoutStyle,
) -> Status {
    if style.is_null() {
        return Status::InvalidArgument;
    }
    unsafe { with_layout(layout, |layout| layout.set_style(node, *style)) }
}

#[no_mangle]
unsafe extern "C" fn domiro_ui_layout_set_padding(layout: *mut DomiroUiLayout, node: Handle, padding: f32) -> Status {
    unsafe { with_layout(layout, |layout| layout.set_padding(node, padding)) }
}

#[no_mangle]
unsafe extern "C" fn domiro_ui_layout_remove(layout: *mut DomiroUiLayout, node: Handle) -> Status {
    unsafe { with_layout(layout, |layout| layout.remove(node)) }
}

#[no_mangle]
unsafe extern "C" fn domiro_ui_layout_compute(layout: *mut DomiroUiLayout, width: f32, height: f32) -> Status {
    unsafe { with_layout(layout, |layout| layout.compute(width, height)) }
}

#[no_mangle]
unsafe extern "C" fn domiro_ui_layout_get_box(
    layout: *mut DomiroUiLayout,
    node: Handle,
    out: *mut DomiroUiLayoutBox,
) -> Status {
    if out.is_null() {
        return Status::InvalidArgument;
    }
    unsafe {
        with_layout(layout, |layout| {
            out.write(layout.get_box(node)?);
            Ok(())
        })
    }
}

#[cfg(test)]
mod tests;
