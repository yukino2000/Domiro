/* Compiled inside js_host.c; matches have no script-readable fields. */
typedef struct { uint32_t slot, generation, token; } ScriptTextMatch;

static JSValue ui_text_call(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv, int op)
{
    (void)self;
    DomiroJsHost *host = JS_GetContextOpaque(ctx);
    const char *binding = scene_binding(host);
    if (!binding || !host->scene_api.ui_text) return op ? JS_FALSE : JS_NULL;
    if (argc < (op == 2 ? 1 : 2) || argc > (op == 0 ? 4 : 2))
        return JS_ThrowTypeError(ctx, "invalid UI text arguments");
    DomiroJsData scope;
    if (!parse_property_target(host, argv[0], &scope)) return JS_EXCEPTION;
    char query[DOMIRO_JS_TEXT_LIMIT + 1] = {0};
    if (!op && !copy_js_text(ctx, argv[1], query, DOMIRO_JS_TEXT_LIMIT, false)) return JS_EXCEPTION;
    const int arg = op ? 1 : 2;
    const uint32_t generation = host->models[host->active_slot].generation;
    uint32_t token = 0, result = 0;
    if (argc > arg && !JS_IsNull(argv[arg]) && !JS_IsUndefined(argv[arg])) {
        const ScriptTextMatch *match = JS_GetOpaque(argv[arg], host->text_match_class);
        if (!match || match->slot != host->active_slot || match->generation != generation) return op ? JS_FALSE : JS_NULL;
        token = match->token;
    }
    if (!op && argc == 4 && !JS_IsBool(argv[3])) return JS_ThrowTypeError(ctx, "reverse must be boolean");
    uint64_t started = 0;
    const bool timed = cpu_ticks(&started);
    bool ok = host->scene_api.ui_text(host->scene_api.context,binding,generation,(unsigned)op,&scope,query,token,
                                     !op && argc == 4 && JS_ToBool(ctx,argv[3]) > 0,&result);
    if (timed) exclude_native_cpu(host,started);
    if (op) return JS_NewBool(ctx,ok);
    if (!ok || !result) return JS_NULL;
    JSValue object = JS_NewObjectProtoClass(ctx, JS_NULL, host->text_match_class);
    if (JS_IsException(object)) return object;
    ScriptTextMatch *match = js_malloc(ctx, sizeof(*match));
    if (!match) { JS_FreeValue(ctx, object); return JS_EXCEPTION; }
    *match = (ScriptTextMatch){host->active_slot,generation,result};
    JS_SetOpaque(object, match);
    if (JS_PreventExtensions(ctx,object) < 0) { JS_FreeValue(ctx, object); return JS_EXCEPTION; }
    return object;
}

static int define_ui_text(JSContext *ctx, JSValueConst scene)
{
    JSValue object = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(object)) return -1;
    static const char *names[] = {"findText","selectText","scrollTo","clearTextSelection"};
    for (int i = 0; i < 4; ++i) {
        JSValue method = JS_NewCFunctionMagic(ctx,ui_text_call,names[i],i == 0 ? 4 : 2,JS_CFUNC_generic_magic,i);
        if (set_data_property(ctx,object,names[i],method) < 0) { JS_FreeValue(ctx,object); return -1; }
    }
    if (JS_PreventExtensions(ctx,object) < 0) { JS_FreeValue(ctx,object); return -1; }
    return set_data_property(ctx,scene,"ui",object);
}
