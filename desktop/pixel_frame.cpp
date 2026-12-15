#include "linux_window_backend.hpp"

namespace domiro::desktop {

cairo_status_t paint_argb32(const Canvas& canvas, PixelFrame frame, Rect destination) {
    if (frame.width <= 0 || frame.height <= 0 || destination.width <= 0 || destination.height <= 0)
        return CAIRO_STATUS_INVALID_SIZE;
    const int min_stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, frame.width);
    if (min_stride < 0 || frame.stride < min_stride || frame.stride % 4 != 0)
        return CAIRO_STATUS_INVALID_STRIDE;
    if (static_cast<std::size_t>(frame.height) > frame.pixels.size() / frame.stride)
        return CAIRO_STATUS_INVALID_SIZE;

    // Cairo takes mutable storage for image surfaces; this one is used only as a source.
    auto* source = cairo_image_surface_create_for_data(const_cast<unsigned char*>(frame.pixels.data()),
                                                       CAIRO_FORMAT_ARGB32, frame.width, frame.height,
                                                       frame.stride);
    const auto status = cairo_surface_status(source);
    if (status == CAIRO_STATUS_SUCCESS) {
        auto* cr = canvas.context;
        cairo_save(cr);
        cairo_rectangle(cr, destination.x, destination.y, destination.width, destination.height);
        cairo_clip(cr);
        cairo_translate(cr, destination.x, destination.y);
        cairo_scale(cr, double(destination.width) / frame.width, double(destination.height) / frame.height);
        cairo_set_source_surface(cr, source, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_NEAREST);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
        cairo_paint(cr);
        cairo_restore(cr);
    }
    cairo_surface_destroy(source);
    return status == CAIRO_STATUS_SUCCESS ? cairo_status(canvas.context) : status;
}

} // namespace domiro::desktop
