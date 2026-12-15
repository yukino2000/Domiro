/* Private JS listener tokens never contain a callable or authority outside their occurrence. */
typedef struct { uint32_t slot, generation, serial; } ListenerToken;

static void clear_listeners(DomiroJsHost *host, Model *model)
{
    for (size_t i = 0; i < DOMIRO_JS_CAP_LIMIT; ++i) {
        Listener *l = &model->listeners[i];
        if (l->serial) JS_FreeValue(host->context, l->fn);
        l->serial = 0;
    }
    /* Do not reuse a token even if this occurrence's mount failed and retries. */
}

static Model *listener_model(DomiroJsHost *host)
{
    if (!host->mounting_factory && !host->running_step) return NULL;
    Model *m = &host->models[host->active_slot];
    if (!m->live || m->external_absent || !charge_ops(host,1)) return NULL;
    return m;
}

static JSValue listen(JSContext *ctx, JSValueConst receiver, int argc, JSValueConst *argv)
{
    (void)receiver;
    DomiroJsHost *host = JS_GetContextOpaque(ctx);
    if (argc != 2 || !JS_IsFunction(ctx,argv[1])) return JS_ThrowTypeError(ctx,"on requires a type and synchronous listener");
    Model *m = listener_model(host);
    if (!m || !m->caps || m->listener_serial == UINT32_MAX) return JS_NULL;
    char type[DOMIRO_JS_NAME_LIMIT+1];
    if (!copy_js_text(ctx,argv[0],type,DOMIRO_JS_NAME_LIMIT,true)) return JS_EXCEPTION;
    size_t index = 0;
    while (index < m->caps->event_count && strcmp(m->caps->events[index],type)) ++index;
    if (index == m->caps->event_count) return JS_NULL;
    for (size_t i = 0; i < DOMIRO_JS_CAP_LIMIT; ++i) {
        Listener *l = &m->listeners[i];
        if (l->serial) continue;
        JSValue token = JS_NewObjectProtoClass(ctx,JS_NULL,host->listener_class);
        if (JS_IsException(token)) return token;
        ListenerToken *data = js_malloc(ctx,sizeof(*data));
        if (!data) { JS_FreeValue(ctx,token); return JS_EXCEPTION; }
        const uint32_t serial = ++m->listener_serial;
        *data = (ListenerToken){host->active_slot,m->generation,serial};
        JS_SetOpaque(token,data);
        if (JS_PreventExtensions(ctx,token) < 0) { JS_FreeValue(ctx,token); return JS_EXCEPTION; }
        *l = (Listener){serial,index,JS_DupValue(ctx,argv[1])};
        return token;
    }
    return JS_NULL;
}

static JSValue unlisten(JSContext *ctx, JSValueConst receiver, int argc, JSValueConst *argv)
{
    (void)receiver;
    DomiroJsHost *host = JS_GetContextOpaque(ctx);
    if (argc != 1) return JS_ThrowTypeError(ctx,"off requires a listener token");
    Model *m = listener_model(host);
    if (!m) return JS_FALSE;
    const ListenerToken *t = JS_GetOpaque(argv[0],host->listener_class);
    if (!t || t->slot != host->active_slot || t->generation != m->generation) return JS_FALSE;
    for (size_t i = 0; i < DOMIRO_JS_CAP_LIMIT; ++i) {
        Listener *l = &m->listeners[i];
        if (l->serial != t->serial) continue;
        JS_FreeValue(ctx,l->fn);
        l->serial = 0;
        return JS_TRUE;
    }
    return JS_FALSE;
}

static DomiroJsStatus call_listener(DomiroJsHost *host,const Model *m,JSValueConst fn,
                                   JSValueConst args[2],DomiroJsError *error)
{
    JSContext *ctx = host->context;
    if (!start_guest(host)) return report(error,DOMIRO_JS_LIMIT,"onEvent",m->source,"callback clock unavailable");
    JSValue callable = JS_DupValue(ctx,fn); /* Listener can remove itself during the call. */
    JSValue result = JS_Call(ctx,callable,JS_UNDEFINED,2,args);
    DomiroJsStatus status = check_result(host,result,"onEvent",m->source,error);
    if (status == DOMIRO_JS_OK && !JS_IsUndefined(result))
        status = report(error,DOMIRO_JS_INVALID,"onEvent",m->source,"event listener must return undefined");
    JS_FreeValues(ctx,result,callable);
    end_guest(host);
    return status;
}

static DomiroJsStatus dispatch_listener_event(DomiroJsHost *host,Model *m,const QueuedEvent *row,DomiroJsError *error)
{
    if (!m->caps) return DOMIRO_JS_OK;
    size_t type = 0;
    while (type < m->caps->event_count && strcmp(m->caps->events[type],row->type)) ++type;
    if (type == m->caps->event_count) return DOMIRO_JS_OK;
    uint32_t newest = m->listener_serial;
    bool legacy = !JS_IsUndefined(m->on_event);
    bool registered = false;
    for (size_t i = 0; i < DOMIRO_JS_CAP_LIMIT; ++i)
        if (m->listeners[i].serial && m->listeners[i].type == type) { registered = true; break; }
    if (!legacy && !registered) return DOMIRO_JS_OK;
    JSValue event = event_object(host->context,row,legacy?NULL:host->run_id);
    if (JS_IsException(event)) return report_exception(host,error,"onEvent",m->source);
    JSValueConst args[] = {host->scene,event};
    DomiroJsStatus status = legacy ? call_listener(host,m,m->on_event,args,error) : DOMIRO_JS_OK;
    if (legacy && registered && status == DOMIRO_JS_OK && *host->run_id) {
        JS_FreeValue(host->context,event);
        event=event_object(host->context,row,host->run_id);
        if (JS_IsException(event)) return report_exception(host,error,"onEvent",m->source);
        args[1]=event;
    }
    for (uint32_t previous = 0; status == DOMIRO_JS_OK;) {
        const Listener *next = NULL;
        for (size_t i = 0; i < DOMIRO_JS_CAP_LIMIT; ++i) {
            const Listener *l = &m->listeners[i];
            if (l->type == type && l->serial > previous && l->serial <= newest && (!next || l->serial < next->serial)) next = l;
        }
        if (!next) break;
        previous = next->serial;
        status = call_listener(host,m,next->fn,args,error);
    }
    JS_FreeValue(host->context,event);
    return status;
}

static int define_event_methods(JSContext *ctx,JSValueConst scene)
{
    JSValue obj = JS_NewObjectProto(ctx,JS_NULL);
    if (JS_IsException(obj)) return -1;
    if (set_data_property(ctx,obj,"publish",JS_NewCFunction(ctx,publish_event,"publish",2)) < 0 ||
        set_data_property(ctx,obj,"on",JS_NewCFunction(ctx,listen,"on",2)) < 0 ||
        set_data_property(ctx,obj,"off",JS_NewCFunction(ctx,unlisten,"off",1)) < 0 ||
        JS_PreventExtensions(ctx,obj) < 0) { JS_FreeValue(ctx,obj); return -1; }
    return set_data_property(ctx,scene,"event",obj);
}
