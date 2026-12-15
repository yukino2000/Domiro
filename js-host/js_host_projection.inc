/* Projection uses the scoped read gateway; it does not change the component ABI. */
static JSValue project_point(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    (void)self;
    DomiroJsHost *host = JS_GetContextOpaque(ctx);
    if (argc != 2 || !plain_object(host, argv[0]))
        return JS_ThrowTypeError(ctx, "project requires a target object and viewport ID");
    const char *binding = scene_binding(host);
    if (!binding || !host->scene_api.get) return JS_NULL;
    DomiroJsData query = {0};
    DomiroJsField *viewport = &query.fields[query.count++];
    strcpy(viewport->key, "projection.viewport");
    viewport->kind = DOMIRO_JS_TEXT;
    if (!copy_js_text(ctx, argv[1], viewport->value.text, DOMIRO_JS_NAME_LIMIT, true)) return JS_EXCEPTION;

    JSPropertyEnum *properties;
    uint32_t count;
    if (JS_GetOwnPropertyNames(ctx, &properties, &count, argv[0], JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_PRIVATE_MASK) < 0)
        return JS_EXCEPTION;
    unsigned seen = 0;
    double coordinates[3] = {0};
    bool ok = count >= 1 && count <= 4;
    if (!ok) JS_ThrowTypeError(ctx, "invalid projection target shape");
    for (uint32_t i = 0; ok && i < count; ++i) {
        char key[DOMIRO_JS_NAME_LIMIT + 1];
        JSValue name = JS_AtomToValue(ctx, properties[i].atom);
        ok = !JS_IsException(name) && copy_js_text(ctx, name, key, DOMIRO_JS_NAME_LIMIT, true);
        JS_FreeValue(ctx, name);
        if (!ok) break;
        JSValue value = get_data_property(ctx, argv[0], properties[i].atom);
        if (JS_IsException(value)) { ok = false; break; }
        if (!strcmp(key,"world") || !strcmp(key,"point")) {
            seen |= !strcmp(key,"world") ? 1u : 16u;
            uint32_t length;
            if (!JS_IsArray(value) || JS_IsProxy(value)) {
                JS_ThrowTypeError(ctx, "projection point must be a Vec3 array");
                ok = false;
            } else if (array_length(ctx, value, &length) < 0) ok = false;
            else if (length != 3) {
                JS_ThrowTypeError(ctx, "projection point must contain three finite numbers");
                ok = false;
            } else for (uint32_t j = 0; j < 3 && ok; ++j)
                ok = read_number(ctx, value, j, &coordinates[j]) == 0;
        } else {
            unsigned bit = !strcmp(key,"instance") ? 2u : !strcmp(key,"mesh") ? 4u : !strcmp(key,"joint") ? 8u : 0;
            if (!bit) {
                JS_ThrowTypeError(ctx, "unknown projection target field");
                ok = false;
            } else {
                seen |= bit;
                DomiroJsField *f = &query.fields[query.count++];
                strcpy(f->key, key);
                f->kind = DOMIRO_JS_TEXT;
                ok = copy_js_text(ctx, value, f->value.text, DOMIRO_JS_TEXT_LIMIT, true);
            }
        }
        JS_FreeValue(ctx, value);
    }
    JS_FreePropertyEnum(ctx, properties, count);
    if (!ok) return JS_EXCEPTION;
    if (seen != 1u && seen != 14u && seen != 30u)
        return JS_ThrowTypeError(ctx, "expected {world} or {instance,mesh,joint,point?}");
    for (unsigned i = 0; i < 3; ++i) {
        DomiroJsField *f = &query.fields[query.count++];
        f->key[0] = "xyz"[i];
        f->kind = DOMIRO_JS_NUMBER;
        f->value.number = coordinates[i];
    }
    DomiroJsPropertyValue out = {0};
    if (!host->scene_api.get(host->scene_api.context, binding, &query, &out) || out.components != 4) return JS_NULL;
    for (unsigned i = 0; i < 4; ++i) if (!isfinite(out.numbers[i])) return JS_NULL;
    JSValue result = JS_NewObject(ctx);
    if (JS_IsException(result)) return result;
    if (set_data_property(ctx,result,"x",JS_NewFloat64(ctx,out.numbers[0])) < 0 ||
        set_data_property(ctx,result,"y",JS_NewFloat64(ctx,out.numbers[1])) < 0 ||
        set_data_property(ctx,result,"depth",JS_NewFloat64(ctx,out.numbers[2])) < 0 ||
        set_data_property(ctx,result,"inside",JS_NewBool(ctx,out.numbers[3] != 0)) < 0) {
        JS_FreeValue(ctx,result);
        return JS_EXCEPTION;
    }
    return result;
}
