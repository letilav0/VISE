//! Clean-room drawable inspector and Wavefront OBJ interchange.
//!
//! `.zdr` bytes are loose RSC8. Bounds sit at system `+0x30` / `+0x40`
//! (the box `scripts/stream-prop/zdr.py` reads). Vertex slots follow
//! `drawable_write.py`. Unknown layouts stay [`SupportBadge::Mount`].

mod obj;
mod walk;

pub use obj::{
    make_calibration_prop_mesh, mesh_to_obj, mesh_to_obj_axes, parse_obj_bytes, parse_obj_to_mesh,
    parse_obj_to_mesh_axes, ObjAxes,
};
pub use walk::{inspect_drawable, DrawableInspect, MaterialSlot};

pub use vise_rsc8;
pub use vise_studio_api as api;

pub fn stub() -> &'static str {
    "vise-drawable"
}
