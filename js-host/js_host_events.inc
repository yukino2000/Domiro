/* Private scene-capability implementation, compiled inside js_host.c. */
static bool bounded_string(const char *s, size_t limit, bool nonempty)
{
    if (!s || (nonempty && !*s)) return false;
    for (size_t i = 0; i <= limit; ++i)
        if (!s[i]) return true;
    return false;
}

static bool name_allowed(const char names[][DOMIRO_JS_NAME_LIMIT + 1], size_t count, const char *name)
{
    for (size_t i = 0; i < count; ++i)
        if (strcmp(names[i], name) == 0) return true;
    return false;
}

static bool grant_names(char names[][DOMIRO_JS_NAME_LIMIT + 1], const char *const *input, size_t count)
{
    if (count > DOMIRO_JS_CAP_LIMIT || (count && !input)) return false;
    for (size_t i = 0; i < count; ++i) {
        if (!bounded_string(input[i], DOMIRO_JS_NAME_LIMIT, true) || strchr(input[i], '*') ||
            name_allowed((const char (*)[DOMIRO_JS_NAME_LIMIT + 1])names, i, input[i])) return false;
        strcpy(names[i], input[i]);
    }
    return true;
}

static bool install_capabilities(DomiroJsHost *host, Model *model, const DomiroJsCapabilities *caps)
{
    if (model->caps) return false;
    if (!caps->event_count && !caps->action_count) return true;
    ModelCaps *grant = calloc(1, sizeof(*grant));
    if (!grant) return false;
    if (!grant_names(grant->events, caps->events, caps->event_count) ||
        !grant_names(grant->actions, caps->actions, caps->action_count)) {
        free(grant);
        return false;
    }
    if (!host->messages) host->messages = calloc(1, sizeof(*host->messages));
    if (!host->messages) { free(grant); return false; }
    grant->event_count = caps->event_count;
    grant->action_count = caps->action_count;
    model->caps = grant;
    return true;
}

bool domiro_js_configure_capabilities(DomiroJsHost *host, DomiroJsHandle handle, const DomiroJsCapabilities *caps)
{
    return live_native(host,handle) && caps && !host->running_step && !host->mounting_factory &&
        host->models[handle.slot].mounted && install_capabilities(host,&host->models[handle.slot],caps);
}

static bool validate_data(const DomiroJsData *data)
{
    if (!data || data->count > DOMIRO_JS_CAP_LIMIT) return false;
    for (size_t i = 0; i < data->count; ++i) {
        const DomiroJsField *f = &data->fields[i];
        if (!bounded_string(f->key, DOMIRO_JS_NAME_LIMIT, true)) return false;
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(f->key, data->fields[j].key)) return false;
        switch (f->kind) {
        case DOMIRO_JS_NULL: case DOMIRO_JS_BOOL: break;
        case DOMIRO_JS_NUMBER: if (!isfinite(f->value.number)) return false; break;
        case DOMIRO_JS_TEXT: if (!bounded_string(f->value.text, DOMIRO_JS_TEXT_LIMIT, false)) return false; break;
        default: return false;
        }
    }
    return true;
}

static bool same_occurrence(DomiroJsHandle a, DomiroJsHandle b)
{
    return a.slot == b.slot && a.generation == b.generation;
}

static void discard_occurrence_work(DomiroJsHost *host, DomiroJsHandle handle)
{
    MessageBuffer *m = host->messages;
    if (!m) return;
    size_t kept = 0;
    for (size_t i = 0; i < m->event_count; ++i) {
        if (!same_occurrence(m->events[i].target, handle)) {
            if (kept != i) m->events[kept] = m->events[i];
            ++kept;
        }
    }
    m->event_count = kept;
    kept = 0;
    for (size_t i = 0; i < m->effect_count; ++i) {
        const size_t source = (m->effect_head + i) % DOMIRO_JS_MESSAGE_LIMIT;
        if (!same_occurrence(m->effects[source].target, handle)) {
            if (kept != i)
                m->effects[(m->effect_head + kept) % DOMIRO_JS_MESSAGE_LIMIT] = m->effects[source];
            ++kept;
        }
    }
    m->effect_count = kept;
}

bool domiro_js_enqueue(DomiroJsHost *host, DomiroJsHandle target, const char *type, const DomiroJsData *data)
{
    if (!live_native(host, target) || host->running_step || host->async_disabled || host->models[target.slot].external_absent ||
        host->models[target.slot].faulted ||
        !bounded_string(type, DOMIRO_JS_NAME_LIMIT, true) || !validate_data(data)) return false;
    const ModelCaps *caps = host->models[target.slot].caps;
    if (!caps || !name_allowed(caps->events, caps->event_count, type) ||
        host->messages->event_count == DOMIRO_JS_MESSAGE_LIMIT) return false;
    QueuedEvent *event = &host->messages->events[host->messages->event_count++];
    event->target = target;
    strcpy(event->type, type);
    event->data.count = data->count;
    memcpy(event->data.fields, data->fields, data->count * sizeof(data->fields[0]));
    return true;
}

bool domiro_js_take_effect(DomiroJsHost *host, DomiroJsEffect *out)
{
    if (!host || !out || host->running_step || !host->messages) return false;
    MessageBuffer *m = host->messages;
    if (!m->effect_count) return false;
    *out = m->effects[m->effect_head];
    m->effect_head = (m->effect_head + 1) % DOMIRO_JS_MESSAGE_LIMIT;
    --m->effect_count;
    return true;
}

static bool plain_object(DomiroJsHost *host, JSValueConst v)
{
    return JS_IsObject(v) && JS_GetClassID(v) == JS_GetClassID(host->scene);
}

/* Data side only: do not execute script getters, proxies, or coercions. */
static JSValue get_data_property(JSContext *ctx, JSValueConst obj, JSAtom atom)
{
    JSPropertyDescriptor desc;
    int found = JS_GetOwnProperty(ctx, &desc, obj, atom);
    if (found < 0) return JS_EXCEPTION;
    if (!found) return JS_UNDEFINED;
    JS_FreeValues(ctx, desc.getter, desc.setter);
    if (!(desc.flags & JS_PROP_GETSET)) return desc.value;
    JS_FreeValue(ctx, desc.value);
    return JS_ThrowTypeError(ctx, "capability requires own data properties");
}

static JSValue named_property(JSContext *ctx, JSValueConst obj, const char *name)
{
    JSAtom atom = JS_NewAtom(ctx, name);
    if (atom == JS_ATOM_NULL) return JS_EXCEPTION;
    JSValue value = get_data_property(ctx, obj, atom);
    JS_FreeAtom(ctx, atom);
    return value;
}

static bool copy_js_text(JSContext *ctx, JSValueConst v, char *out, size_t limit, bool nonempty)
{
    if (JS_IsString(v)) {
        size_t n;
        const char *p = JS_ToCStringLen(ctx, &n, v);
        if (!p) return false;
        bool ok = n <= limit && (!nonempty || n) && !memchr(p, 0, n);
        if (ok) memcpy(out, p, n + 1);
        JS_FreeCString(ctx, p);
        if (ok) return true;
    }
    JS_ThrowTypeError(ctx, "capability string is invalid or exceeds limit");
    return false;
}

static bool parse_fields(DomiroJsHost *host, JSValueConst obj, DomiroJsData *out)
{
    JSContext *ctx = host->context;
    if (!plain_object(host, obj)) {
        JS_ThrowTypeError(ctx, "action arguments must be a plain data object");
        return false;
    }
    /* QuickJS enumerates these without running user code on plain objects. */
    JSPropertyEnum *props;
    uint32_t count;
    if (JS_GetOwnPropertyNames(ctx, &props, &count, obj, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_PRIVATE_MASK) < 0)
        return false;
    bool ok = count <= DOMIRO_JS_CAP_LIMIT;
    if (!ok) JS_ThrowRangeError(ctx, "too many action arguments");
    for (uint32_t i = 0; ok && i < count; ++i) {
        DomiroJsField *f = &out->fields[i];
        JSValue key = JS_AtomToValue(ctx, props[i].atom);
        ok = !JS_IsException(key) && copy_js_text(ctx, key, f->key, DOMIRO_JS_NAME_LIMIT, true);
        JS_FreeValue(ctx, key);
        if (!ok) break;
        JSValue value = get_data_property(ctx, obj, props[i].atom);
        if (JS_IsNull(value)) f->kind = DOMIRO_JS_NULL;
        else if (JS_IsBool(value)) { f->kind = DOMIRO_JS_BOOL; f->value.boolean = JS_ToBool(ctx, value) > 0; }
        else if (JS_IsString(value)) { f->kind = DOMIRO_JS_TEXT; ok = copy_js_text(ctx, value, f->value.text, DOMIRO_JS_TEXT_LIMIT, false); }
        else if (JS_IsNumber(value)) {
            f->kind = DOMIRO_JS_NUMBER;
            ok = JS_ToFloat64(ctx, &f->value.number, value) == 0 && isfinite(f->value.number);
            if (!ok) JS_ThrowTypeError(ctx, "expected finite action argument");
        } else {
            ok = false;
            if (!JS_IsException(value)) JS_ThrowTypeError(ctx, "expected scalar action argument");
        }
        JS_FreeValue(ctx, value);
    }
    JS_FreePropertyEnum(ctx, props, count);
    if (ok) out->count = count;
    return ok;
}

static JSValue call_action(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    (void)self;
    DomiroJsHost *host = JS_GetContextOpaque(ctx);
    if (!host->running_step || argc != 2)
        return JS_ThrowTypeError(ctx, "callAction requires a behavior callback, name and args");
    Model *model = &host->models[host->active_slot];
    char action[DOMIRO_JS_NAME_LIMIT + 1];
    if (!copy_js_text(ctx, argv[0], action, DOMIRO_JS_NAME_LIMIT, true)) return JS_EXCEPTION;
    if (!model->caps || !name_allowed(model->caps->actions, model->caps->action_count, action))
        return JS_ThrowReferenceError(ctx, "undeclared behavior action");
    MessageBuffer *m = host->messages;
    if (m->effect_count == DOMIRO_JS_MESSAGE_LIMIT)
        return JS_ThrowRangeError(ctx, "behavior effect queue full");
    DomiroJsEffect *effect = &m->effects[(m->effect_head + m->effect_count) % DOMIRO_JS_MESSAGE_LIMIT];
    if (!parse_fields(host, argv[1], &effect->args)) return JS_EXCEPTION;
    effect->target = (DomiroJsHandle){host, host->active_slot, model->generation};
    strcpy(effect->action, action);
    ++m->effect_count;
    return JS_UNDEFINED;
}

static int set_data_property(JSContext *ctx, JSValueConst obj, const char *key, JSValue value)
{
    if (JS_IsException(value)) return -1;
    return JS_DefinePropertyValueStr(ctx, obj, key, value, JS_PROP_ENUMERABLE | JS_PROP_THROW);
}

static JSValue event_object(JSContext *ctx, const QueuedEvent *event,const char *run_id)
{
    JSValue obj = JS_NewObjectProto(ctx, JS_NULL), data = JS_UNDEFINED;
    if (JS_IsException(obj)) return obj;
    data = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(data)) goto fail;
    for (size_t i = 0; i < event->data.count; ++i) {
        const DomiroJsField *f = &event->data.fields[i];
        JSValue v = JS_NULL;
        if (f->kind == DOMIRO_JS_TEXT) v = JS_NewString(ctx, f->value.text);
        if (f->kind == DOMIRO_JS_BOOL) v = JS_NewBool(ctx, f->value.boolean);
        if (f->kind == DOMIRO_JS_NUMBER) v = JS_NewFloat64(ctx, f->value.number);
        if (set_data_property(ctx, data, f->key, v) < 0) goto fail;
    }
    if (JS_PreventExtensions(ctx,data) < 0) goto fail;
    if (set_data_property(ctx, obj, "type", JS_NewString(ctx, event->type)) < 0 ||
        set_data_property(ctx, obj, "data", JS_DupValue(ctx, data)) < 0 ||
        (run_id && *run_id && set_data_property(ctx,obj,"runId",JS_NewString(ctx,run_id))<0) ||
        JS_PreventExtensions(ctx,obj) < 0) goto fail;
    JS_FreeValue(ctx, data);
    return obj;
fail:
    JS_FreeValues(ctx, obj, data);
    return JS_EXCEPTION;
}
