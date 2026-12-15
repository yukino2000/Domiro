#include "js_host.h"
#include "js_host_bytecode.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static void expect_position(DomiroJsHost *host, DomiroJsHandle handle, double x, double y, double z)
{
    DomiroJsPosition p;
    CHECK(domiro_js_get_position(host, handle, &p));
    CHECK(p.x == x && p.y == y && p.z == z);
}

static void expect_status(DomiroJsStatus actual, DomiroJsStatus expected, const DomiroJsError *error)
{
    if (actual != expected) {
        fprintf(stderr, "expected status %d, got %d (%s, %s): %s\n", expected, actual,
                error->phase, error->source, error->message);
        exit(EXIT_FAILURE);
    }
}

static void expect_step(DomiroJsHost *host, DomiroJsStatus expected, DomiroJsError *error)
{
    DomiroJsStatus actual = domiro_js_fixed_step(host, 0.25, error);
    expect_status(actual, expected, error);
}

static void mount(DomiroJsHost *host, DomiroJsHandle handle, const char *label, const char *source,
                  const DomiroJsHandle *refs, size_t ref_count)
{
    DomiroJsError error;
    DomiroJsStatus actual = domiro_js_mount_trusted(host, handle, label, source, refs, ref_count, &error);
    expect_status(actual, DOMIRO_JS_OK, &error);
}

static void model_lifecycle(void)
{
    static const char mover[] =
        "(self, [other]) => (scene, dt) => {"
        "  const [[x, y, z], [ox, oy, oz]] = scene.readPositions([self, other]);"
        "  scene.writePositions([[self, x + 4 * dt, y, z], [other, ox, oy + 2, oz]]);"
        "}";
    static const char observer[] =
        "(self, [mover]) => {"
        "  let ticks = 0;"
        "  return (scene, dt) => {"
        "    ++ticks;"
        "    if (ticks === 3) {"
        "      try { scene.writePositions([[self, -1, 0, 0], [mover, -1, 0, 0]]); }"
        "      catch (error) { if (error instanceof ReferenceError) return; throw error; }"
        "      throw Error('stale batch accepted');"
        "    }"
        "    if (ticks === 4) { scene.writePositions([[mover, -2, 0, 0]]); return; }"
        "    const [[x]] = scene.readPositions([mover]);"
        "    scene.writePositions([[self, x, 0, 0]]);"
        "  };"
        "}";
    static const char replacement_mover[] =
        "self => (scene, dt) => {"
        "  const [[x, y, z]] = scene.readPositions([self]);"
        "  scene.writePositions([[self, x + 10, y, z]]);"
        "}";
    DomiroJsHost *host = domiro_js_create();
    DomiroJsHost *foreign = domiro_js_create();
    CHECK(host && foreign);
    DomiroJsHandle first, watching, secondary, replacement, foreign_model;
    CHECK(domiro_js_add_model(host, (DomiroJsPosition){2, 3, 4}, &first));
    CHECK(domiro_js_add_model(host, (DomiroJsPosition){9, 0, 0}, &watching));
    CHECK(domiro_js_add_model(host, (DomiroJsPosition){10, 20, 30}, &secondary));
    CHECK(domiro_js_add_model(foreign, (DomiroJsPosition){0}, &foreign_model));
    DomiroJsPosition out;
    CHECK(!domiro_js_get_position(host, foreign_model, &out));
    DomiroJsError error;
    DomiroJsStatus actual = domiro_js_mount_trusted(host, first, "foreign.js", mover, &foreign_model, 1, &error);
    expect_status(actual, DOMIRO_JS_INVALID, &error);
    domiro_js_destroy(foreign);

    mount(host, first, "mover.js", mover, &secondary, 1);
    mount(host, watching, "observer.js", observer, &first, 1);
    expect_position(host, first, 2, 3, 4); /* mount does not tick */
    expect_step(host, DOMIRO_JS_OK, &error);
    expect_position(host, first, 3, 3, 4);
    expect_position(host, watching, 2, 0, 0); /* snapshots precede ALL writes */
    expect_position(host, secondary, 10, 22, 30);
    expect_step(host, DOMIRO_JS_OK, &error);
    expect_position(host, first, 4, 3, 4);
    expect_position(host, watching, 3, 0, 0);
    expect_position(host, secondary, 10, 24, 30);

    CHECK(domiro_js_unmount(host, first));
    CHECK(!domiro_js_get_position(host, first, &out));
    CHECK(domiro_js_add_model(host, (DomiroJsPosition){100, 0, 0}, &replacement));
    CHECK(replacement.slot == first.slot && replacement.generation != first.generation);
    CHECK(!domiro_js_unmount(host, first));
    mount(host, replacement, "replacement.js", replacement_mover, NULL, 0);
    expect_step(host, DOMIRO_JS_OK, &error); /* JS catches stale handle; partial batch discarded */
    expect_position(host, watching, 3, 0, 0);
    expect_position(host, replacement, 110, 0, 0);
    expect_position(host, secondary, 10, 24, 30); /* original lifecycle callback gone */
    expect_step(host, DOMIRO_JS_EXCEPTION, &error);
    CHECK(strcmp(error.phase, "fixedUpdate") == 0 && strcmp(error.source, "observer.js") == 0);
    CHECK(strstr(error.message, "stale model handle"));
    expect_position(host, replacement, 110, 0, 0); /* uncaught failure rolls back the whole step */
    CHECK(domiro_js_unmount(host, watching));
    expect_step(host, DOMIRO_JS_OK, &error);
    expect_position(host, replacement, 120, 0, 0);
    domiro_js_destroy(host);
}

static void trusted_source_and_budgets(void)
{
    DomiroJsHost *host = domiro_js_create();
    CHECK(host);
    DomiroJsHandle model;
    const DomiroJsPosition origin = {0};
    CHECK(domiro_js_add_model(host, origin, &model));
    DomiroJsError error;
    DomiroJsStatus actual = domiro_js_mount_trusted(host, model, "syntax.js", "(", NULL, 0, &error);
    expect_status(actual, DOMIRO_JS_EXCEPTION, &error);
    CHECK(strcmp(error.phase, "evaluate") == 0 && strcmp(error.source, "syntax.js") == 0);
    actual = domiro_js_mount_trusted(host, model, "memory.js", "() => { new ArrayBuffer(16 * 1024 * 1024); }",
                                   NULL, 0, &error);
    expect_status(actual, DOMIRO_JS_EXCEPTION, &error);
    CHECK(strstr(error.message, "out of memory"));
    mount(host, model, "budget.js",
          "self => (scene, dt) => { scene.writePositions([[self, 99, 0, 0]]); for (;;) {} }", NULL, 0);
    expect_step(host, DOMIRO_JS_LIMIT, &error);
    CHECK(strcmp(error.source, "budget.js") == 0);
    expect_position(host, model, 0, 0, 0);
    CHECK(domiro_js_unmount(host, model));

    CHECK(domiro_js_add_model(host, origin, &model));
    mount(host, model, "capabilities.js",
          "self => {"
          "  if (typeof std !== 'undefined' || typeof os !== 'undefined' || typeof load !== 'undefined' ||"
          "      typeof require !== 'undefined' || typeof fetch !== 'undefined') throw Error('extra capabilities');"
          "  return (scene, dt) => {"
          "    try { scene.readPositions([{}]); throw Error('forged handle accepted'); }"
          "    catch (error) { if (!(error instanceof TypeError)) throw error; }"
          "    for (let i = 0; i < 5; i++) scene.readPositions(Array(64).fill(self));"
          "  };"
          "}", NULL, 0);
    expect_step(host, DOMIRO_JS_EXCEPTION, &error);
    CHECK(strstr(error.message, "scene batch limit exceeded"));
    CHECK(domiro_js_unmount(host, model));

    CHECK(domiro_js_add_model(host, origin, &model));
    mount(host, model, "jobs.js",
          "self => (scene, dt) => {"
          "  scene.writePositions([[self, 99, 0, 0]]);"
          "  Promise.resolve().then(() => { scene.writePositions([[self, 42, 0, 0]]); });"
          "}", NULL, 0);
    expect_step(host, DOMIRO_JS_ASYNC, &error);
    expect_position(host, model, 0, 0, 0);
    expect_step(host, DOMIRO_JS_ASYNC, &error);
    domiro_js_destroy(host);
}

static void mount_events(DomiroJsHost *host,DomiroJsHandle model,const char *id,const char *program)
{
    DomiroJsError error;
    const char *types[]={"entry.submit","action.completed","message.note"};
    const char *actions[]={"record"};
    const DomiroJsCapabilities caps={types,3,actions,1};
    CHECK(domiro_js_identify_model(host,model,id,false));
    expect_status(domiro_js_mount_capable_trusted(host,model,id,program,NULL,0,NULL,0,&caps,false,&error),
                  DOMIRO_JS_OK,&error);
}

static void expect_effect(DomiroJsHost *host,const char *expected)
{
    DomiroJsEffect effect;
    CHECK(domiro_js_take_effect(host,&effect));
    CHECK(!strcmp(effect.action,"record") && effect.args.count==1 &&
          effect.args.fields[0].kind==DOMIRO_JS_TEXT && !strcmp(effect.args.fields[0].value.text,expected));
}

static void event_listeners(void)
{
    DomiroJsHost *a=domiro_js_create(),*b=domiro_js_create();
    CHECK(a && b);
    const char *source=
        "(self,refs,scene)=>{"
        " const log=(s,line)=>s.callAction('record',{line});"
        " if(scene.event.on('action.cancelled',()=>{})!==null) throw Error('grant widened');"
        " if(scene.event.off({})) throw Error('forged token');"
        " let late=null;"
        " const first=scene.event.on('action.completed',(s,e)=>{"
        "   if(e.data.clip!=='one'||!e.runId||!Object.isFrozen(e.data)) throw Error('invalid event');"
        "   log(s,e.runId);"
        "   if(!s.event.off(first)||s.event.off(first)||!s.event.off(second)) throw Error('lease off');"
        "   late=s.event.on('action.completed',(s)=>{log(s,'late');s.event.off(late);});"
        " });"
        " const second=scene.event.on('action.completed',()=>{throw Error('removed callback ran');});"
        " if(!first||!second)throw Error('missing listeners');"
        " return {onEvent(s,e){if('runId' in e)throw Error('legacy envelope changed');log(s,'legacy');}};"
        "}";
    DomiroJsHandle x,y;
    CHECK(domiro_js_add_model(a,(DomiroJsPosition){0},&x));
    CHECK(domiro_js_add_model(b,(DomiroJsPosition){0},&y));
    domiro_js_configure_dispatch(a,NULL,"private-A");
    domiro_js_configure_dispatch(b,NULL,"private-B");
    mount_events(a,x,"x",source);
    mount_events(b,y,"x",source);
    DomiroJsData data={.count=1,.fields={{.key="clip",.kind=DOMIRO_JS_TEXT,.value.text="one"}}};
    DomiroJsEffect effect;
    DomiroJsError error;
    CHECK(!domiro_js_enqueue(a,x,"action.cancelled",&data));
    CHECK(!domiro_js_enqueue(b,x,"action.completed",&data));
    CHECK(domiro_js_enqueue(a,x,"action.completed",&data));
    CHECK(domiro_js_enqueue(a,x,"action.completed",&data));
    expect_step(a,DOMIRO_JS_OK,&error);
    expect_effect(a,"legacy");expect_effect(a,"private-A");expect_effect(a,"legacy");expect_effect(a,"late");
    CHECK(!domiro_js_take_effect(a,&effect));
    CHECK(!domiro_js_take_effect(b,&effect));
    CHECK(domiro_js_enqueue(b,y,"action.completed",&data));
    expect_step(b,DOMIRO_JS_OK,&error);
    expect_effect(b,"legacy");expect_effect(b,"private-B");
    CHECK(!domiro_js_take_effect(b,&effect));
    domiro_js_destroy(a);
    domiro_js_destroy(b);
}

typedef struct { unsigned searches,faults; char detail[256]; } TestSearch;
static bool delayed_native_search(void *context,const char *id,uint32_t generation,unsigned op,
                                  const DomiroJsData *scope,const char *query,uint32_t match,bool reverse,uint32_t *result)
{
    (void)generation;(void)scope;(void)match;(void)reverse;
    TestSearch *state=context;
    CHECK(!strcmp(id,"search")&&op==0&&!strcmp(query,"probe"));
    if(!state->searches){
#ifdef _WIN32
        Sleep(75);
#else
        struct timespec delay={0,75000000};
        nanosleep(&delay,NULL);
#endif
    }
    ++state->searches;
    *result=state->searches;
    return true;
}
static void note_fault(void *context,const char *id,const DomiroJsError *error)
{
    TestSearch *state=context;
    CHECK(!strcmp(id,"bad"));
    ++state->faults;
    snprintf(state->detail,sizeof(state->detail),"%s",error->message);
}

static void budget_and_binding_isolation(void)
{
    DomiroJsHost *host=domiro_js_create();
    DomiroJsHandle bad,search;
    CHECK(host&&domiro_js_add_model(host,(DomiroJsPosition){0},&bad));
    CHECK(domiro_js_add_model(host,(DomiroJsPosition){0},&search));
    TestSearch t={0};
    const DomiroJsSceneApi api={.context=&t,.ui_text=delayed_native_search};
    domiro_js_set_scene_api(host,&api);
    domiro_js_configure_dispatch(host,note_fault,"stress");
    mount_events(host,bad,"bad",
        "(self,refs,s)=>{s.event.on('entry.submit',(s)=>{"
        "s.writePositions([[self,9,0,0]]);s.callAction('record',{line:'lost'});for(;;){}"
        "});}");
    mount_events(host,search,"search",
        "(self,refs,s)=>{s.event.on('entry.submit',(s)=>{"
        "if(!s.ui.findText({panel:'p',node:'root'},'probe'))throw Error('lost native result');"
        "s.callAction('record',{line:'searched'});});}");
    const DomiroJsData data={0};
    DomiroJsEffect effect;
    CHECK(domiro_js_enqueue(host,bad,"entry.submit",&data));
    DomiroJsError error;
    for(unsigned i=0;i<100;++i){
        CHECK(domiro_js_enqueue(host,search,"entry.submit",&data));
        expect_step(host,DOMIRO_JS_OK,&error);
        expect_effect(host,"searched");
        CHECK(!domiro_js_take_effect(host,&effect));
    }
    CHECK(t.searches==100&&t.faults==1&&strstr(t.detail,"budget"));
    expect_position(host,bad,0,0,0);
    CHECK(!domiro_js_enqueue(host,bad,"entry.submit",&data));
    CHECK(domiro_js_unmount(host,bad)&&domiro_js_add_model(host,(DomiroJsPosition){0},&bad));
    mount_events(host,bad,"bad",
        "(self,refs,s)=>{s.event.on('entry.submit',()=>{Promise.resolve().then(()=>{throw Error('job ran');});});}");
    CHECK(domiro_js_enqueue(host,bad,"entry.submit",&data)&&domiro_js_enqueue(host,search,"entry.submit",&data));
    expect_step(host,DOMIRO_JS_OK,&error);
    expect_effect(host,"searched");
    CHECK(t.searches==101&&t.faults==2&&strstr(t.detail,"queued JS jobs"));
    domiro_js_destroy(host);
}

int main(void)
{
    model_lifecycle();
    trusted_source_and_budgets();
    event_listeners();
    budget_and_binding_isolation();
    puts("Behavior lifecycle and limits passed");
    return EXIT_SUCCESS;
}
