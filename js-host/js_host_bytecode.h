#ifndef DOMIRO_JS_HOST_BYTECODE_H
#define DOMIRO_JS_HOST_BYTECODE_H
#include "js_host.h"
#ifdef __cplusplus
extern "C" {
#endif
#define DOMIRO_JS_BYTECODE_LIMIT (1024u * 1024u)
/* Produces trusted local bytes; compiles but never executes source. */
DomiroJsStatus domiro_js_compile(DomiroJsHost *, const char *label, const char *source,
                                uint8_t **bytes, size_t *size, DomiroJsError *);
void domiro_js_free_compiled(uint8_t *);
/* Internal decoder. Caller MUST establish trusted compiler provenance and
 * verify artifact pairing before calling; never accept untrusted bytes. */
DomiroJsStatus domiro_js_mount_capable_trusted(DomiroJsHost *, DomiroJsHandle,
    const char *label, const char *source, const DomiroJsHandle *refs, size_t ref_count,
    const uint8_t *bytes, size_t size, const DomiroJsCapabilities *, bool positions_readonly, DomiroJsError *);
bool domiro_js_seed_external_position(DomiroJsHost *, DomiroJsHandle, const DomiroJsPosition *);
#ifdef __cplusplus
}
#endif
#endif
