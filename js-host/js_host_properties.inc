/* Private, callback-only access to the authenticated owner's capability gateway. */
bool domiro_js_identify_model(DomiroJsHost *host, DomiroJsHandle model, const char *id, bool controller)
{
    if (!live_native(host, model) || host->running_step || !bounded_string(id, DOMIRO_JS_NAME_LIMIT, true))
        return false;
    char *binding = host->models[model.slot].binding_id;
    if (*binding) return false;
    strcpy(binding, id);
    host->models[model.slot].controller = controller;
    return true;
}

void domiro_js_set_scene_api(DomiroJsHost *host, const DomiroJsSceneApi *api)
{
    if (host && !host->running_step) host->scene_api = api ? *api : (DomiroJsSceneApi){0};
}

static const char *scene_binding(DomiroJsHost *host)
{
    if (!host->running_step) return NULL;
    const Model *model = &host->models[host->active_slot];
    if (!model->live || !model->mounted || model->external_absent || !*model->binding_id) return NULL;
    if (!charge_ops(host,1)) return NULL;
    return model->binding_id;
}

static bool parse_property_target(DomiroJsHost *host, JSValueConst object, DomiroJsData *target)
{
    if (!parse_fields(host, object, target)) return false;
    if (!target->count || target->count > 5) {
        JS_ThrowTypeError(host->context, "expected typed property target");
        return false;
    }
    for (size_t i = 0; i < target->count; ++i) if (target->fields[i].kind != DOMIRO_JS_TEXT) {
        JS_ThrowTypeError(host->context, "property target fields must be strings");
        return false;
    }
    return true;
}

static bool parse_property_value(JSContext *ctx, JSValueConst value, DomiroJsPropertyValue *out)
{
    if (JS_IsString(value)) return copy_js_text(ctx, value, out->text, DOMIRO_JS_TEXT_LIMIT, false);
    if (JS_IsBool(value)) {
        out->components = DOMIRO_JS_PROPERTY_BOOL;
        out->numbers[0] = JS_ToBool(ctx, value);
        return true;
    }
    if (JS_IsNumber(value) && JS_ToFloat64(ctx, out->numbers, value) == 0 && isfinite(out->numbers[0])) {
        out->components = 1;
        return true;
    }
    if (JS_IsArray(value) && !JS_IsProxy(value)) {
        uint32_t count;
        if (array_length(ctx, value, &count) < 0) return false;
        if (count == 9 || count == 16) {
            for (uint32_t i = 0; i < count; ++i)
                if (read_number(ctx, value, i, &out->matrix[i]) < 0) return false;
            out->components = count == 9 ? DOMIRO_JS_PROPERTY_MAT3 : DOMIRO_JS_PROPERTY_MAT4;
            return true;
        }
        if (count >= 2 && count <= 4) {
            bool boolean = false;
            for (uint32_t i = 0; i < count; ++i) {
                JSValue lane = array_item(ctx, value, i);
                if (JS_IsException(lane)) return false;
                if (i == 0) boolean = JS_IsBool(lane);
                const bool valid = boolean ? JS_IsBool(lane) :
                    JS_IsNumber(lane) && JS_ToFloat64(ctx, &out->numbers[i], lane) == 0 && isfinite(out->numbers[i]);
                if (valid && boolean) out->numbers[i] = JS_ToBool(ctx, lane);
                JS_FreeValue(ctx, lane);
                if (!valid) break;
                if (i + 1 == count) {
                    out->components = boolean ? DOMIRO_JS_PROPERTY_BVEC2 + count - 2 : count;
                    return true;
                }
            }
            JS_ThrowTypeError(ctx, "property arrays require uniformly boolean or finite numeric lanes");
            return false;
        }
    }
    JS_ThrowTypeError(ctx, "property value must be text, a boolean, a finite number, a vector or a flat matrix");
    return false;
}

static JSValue get_property(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    (void)self;
    DomiroJsHost *host = JS_GetContextOpaque(ctx);
    const char *binding = scene_binding(host);
    if (argc != 1) return JS_ThrowTypeError(ctx, "get requires one target");
    if (!binding || !host->scene_api.get) return JS_NULL;
    DomiroJsData target;
    if (!parse_property_target(host, argv[0], &target)) return JS_EXCEPTION;
    DomiroJsPropertyValue out = {0};
    uint64_t started = 0;
    const bool timed = cpu_ticks(&started);
    bool ok = host->scene_api.get(host->scene_api.context, binding, &target, &out);
    if (timed) exclude_native_cpu(host,started);
    if (!ok) return JS_NULL;
    if (!out.components) return bounded_string(out.text, DOMIRO_JS_TEXT_LIMIT, false) ? JS_NewString(ctx, out.text) : JS_NULL;
    const uint32_t bool_width = domiro_js_property_bool_width(out.components);
    const uint32_t int_width = domiro_js_property_int_width(out.components);
    const uint32_t uint_width = domiro_js_property_uint_width(out.components);
    const uint32_t dimension = domiro_js_property_matrix_dimension(out.components);
    const uint32_t width = dimension ? dimension * dimension :
        bool_width ? bool_width : int_width ? int_width : uint_width ? uint_width : out.components;
    if (!dimension && width > 4) return JS_NULL;
    const double *lanes = dimension ? out.matrix : out.numbers;
    for (uint32_t i = 0; i < width; ++i) {
        const double n = lanes[i];
        if (!isfinite(n) || (bool_width && n != 0 && n != 1) ||
            (int_width && (trunc(n) != n || n < INT32_MIN || n > INT32_MAX)) ||
            (uint_width && (trunc(n) != n || n < 0 || n > UINT32_MAX))) return JS_NULL;
    }
    if (width == 1) return bool_width ? JS_NewBool(ctx, out.numbers[0] != 0) :
        int_width ? JS_NewInt32(ctx, (int32_t)out.numbers[0]) :
        uint_width ? JS_NewUint32(ctx, (uint32_t)out.numbers[0]) : JS_NewFloat64(ctx, out.numbers[0]);
    JSValue result = JS_NewArray(ctx);
    if (JS_IsException(result)) return result;
    for (uint32_t i = 0; i < width; ++i) {
        const double n = lanes[i];
        if (define_item(ctx, result, i, bool_width ? JS_NewBool(ctx, n != 0) :
                int_width ? JS_NewInt32(ctx, (int32_t)n) :
                uint_width ? JS_NewUint32(ctx, (uint32_t)n) : JS_NewFloat64(ctx, n)) >= 0) continue;
        JS_FreeValue(ctx, result);
        return JS_EXCEPTION;
    }
    return result;
}

static JSValue set_property(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    (void)self;
    DomiroJsHost *host = JS_GetContextOpaque(ctx);
    const char *binding = scene_binding(host);
    if (argc != 2) return JS_ThrowTypeError(ctx, "set requires a target and value");
    if (!binding || !host->scene_api.set) return JS_FALSE;
    DomiroJsData target;
    DomiroJsPropertyValue value = {0};
    if (!parse_property_target(host, argv[0], &target) || !parse_property_value(ctx, argv[1], &value)) return JS_EXCEPTION;
    uint64_t started = 0;
    const bool timed = cpu_ticks(&started);
    bool ok = host->scene_api.set(host->scene_api.context, binding, &target, &value);
    if (timed) exclude_native_cpu(host,started);
    return JS_NewBool(ctx,ok);
}

static JSValue publish_event(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    (void)self;
    DomiroJsHost *host = JS_GetContextOpaque(ctx);
    const char *binding = scene_binding(host);
    if (argc != 2) return JS_ThrowTypeError(ctx, "publish requires a type and payload");
    if (!binding || !host->scene_api.publish) return JS_FALSE;
    char type[DOMIRO_JS_NAME_LIMIT + 1];
    DomiroJsData payload;
    if (!copy_js_text(ctx, argv[0], type, DOMIRO_JS_NAME_LIMIT, true) || !parse_fields(host, argv[1], &payload)) return JS_EXCEPTION;
    uint64_t started = 0;
    const bool timed = cpu_ticks(&started);
    bool ok = host->scene_api.publish(host->scene_api.context, binding, type, &payload);
    if (timed) exclude_native_cpu(host,started);
    return JS_NewBool(ctx,ok);
}

static int define_capability(JSContext *ctx, JSValueConst scene, const char *group,
                             const char *first, JSCFunction *fn, const char *second, JSCFunction *fn2)
{
    JSValue object = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(object)) return -1;
    if (set_data_property(ctx, object, first, JS_NewCFunction(ctx, fn, first, 1)) < 0 ||
        (second && set_data_property(ctx, object, second, JS_NewCFunction(ctx, fn2, second, 2)) < 0) ||
        JS_PreventExtensions(ctx, object) < 0) {
        JS_FreeValue(ctx, object);
        return -1;
    }
    return set_data_property(ctx, scene, group, object);
}
