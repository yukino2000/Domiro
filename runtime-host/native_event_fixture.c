#include "domiro_frame_behavior.h"
#include <string.h>

#define TEXT(s) ((DomiroFrameText){(s), sizeof(s)-1})

static int same(DomiroFrameText text, const char* word) {
    const size_t size = strlen(word);
    return text.size == size && !memcmp(text.data,word,size);
}
static const DomiroFrameActionArg* field(const DomiroFrameEvent* event,const char* key) {
    for (uint32_t i=0;i<event->field_count;++i)
        if(same(event->fields[i].key,key)) return &event->fields[i];
    return 0;
}
static int text_is(const DomiroFrameEvent* event,const char* key,const char* value) {
    const DomiroFrameActionArg* arg=field(event,key);
    return arg&&arg->kind==DOMIRO_FRAME_ACTION_STRING&&same(arg->value.string,value);
}
static int controller, mover, denied_self_write;
static DomiroFrameResult DOMIRO_FRAME_CALL mount(const DomiroFrameCreate* create,void** state) {
    /* One listener and at most one mover per test process. */
    *state=0;
    if(create->ref_count){
        if(create->ref_count!=1||!create->self.scene||!create->refs[0].writable||
           strcmp(create->refs[0].name,"target"))return DOMIRO_FRAME_CALLBACK_FAILED;
        *state=&mover;
    }else{
        controller=create->self.scene==0;
        if(controller&&(create->self.slot||create->self.generation))return DOMIRO_FRAME_CALLBACK_FAILED;
        denied_self_write=0;
    }
    return DOMIRO_FRAME_OK;
}
static void DOMIRO_FRAME_CALL unmount(void* state) {(void)state;}
static DomiroFrameResult DOMIRO_FRAME_CALL tick(void* state,const DomiroFrameStep* step) {
    if(state==&mover){
        for(uint32_t i=0;i<step->event_count;++i){
            if(!same(step->events[i].type,"message.move")||
               step->ref_count!=1||!step->refs[0].alive)return DOMIRO_FRAME_CALLBACK_FAILED;
            const DomiroFramePositionWrite change={step->refs[0].handle,{1,2,3}};
            if(step->stage_positions(step->write_context,&change,1)!=DOMIRO_FRAME_OK)
                return DOMIRO_FRAME_CALLBACK_FAILED;
        }
        return DOMIRO_FRAME_OK;
    }
    if(controller?(step->self.alive||step->self.handle.scene||step->self.handle.slot||
                   step->self.handle.generation||step->ref_count):!step->self.alive)
        return DOMIRO_FRAME_CALLBACK_FAILED;
    for(uint32_t i=0;i<step->event_count;++i){
        const DomiroFrameEvent* event=&step->events[i];
        DomiroFrameText observed={0};
        int rollback=0;
        if(same(event->type,"message.readonly")){
            if(controller||step->self.position.x!=1||step->self.position.y!=2||step->self.position.z!=3)
                return DOMIRO_FRAME_CALLBACK_FAILED;
            const DomiroFramePositionWrite change={step->self.handle,{9,9,9}};
            denied_self_write=step->stage_positions(step->write_context,&change,1)==DOMIRO_FRAME_READ_ONLY;
            return DOMIRO_FRAME_OK; /* Rejected staging must not get committed even when the callback returns OK. */
        }else if(same(event->type,"message.inspect")){
            if(controller||!denied_self_write||step->self.position.x!=1||step->self.position.y!=2||step->self.position.z!=3)
                return DOMIRO_FRAME_CALLBACK_FAILED;
            observed=TEXT("read-only");
        }else if(same(event->type,"message.note")){
            rollback=text_is(event,"message","rollback");
            if(!rollback&&!text_is(event,"message","input"))return 1;
            observed=TEXT("message");
            const DomiroFrameActionRequest action={TEXT("follow"),0,0};
            if(step->stage_action(step->write_context,&action)!=DOMIRO_FRAME_OK)return 1;
        }else if(same(event->type,"action.completed")){
            if(!text_is(event,"action","follow"))return 1;
            const DomiroFrameActionArg* execution=field(event,"executionId");
            if(!execution||execution->kind!=DOMIRO_FRAME_ACTION_STRING||execution->value.string.size<38)return 1;
            observed=TEXT("completed");
        }else if(same(event->type,"fixture.seed")){
            if(!text_is(event,"label","static"))return 1;
            observed=TEXT("public");
        }else if(same(event->type,"connection.changed")){
            const DomiroFrameActionArg* attached=field(event,"attached");
            const DomiroFrameActionArg* count=field(event,"connections");
            if(!attached||attached->kind!=DOMIRO_FRAME_ACTION_BOOL||!count||count->kind!=DOMIRO_FRAME_ACTION_NUMBER||
                count->value.number!=(double)attached->value.boolean)return 1;
            observed=attached->value.boolean?TEXT("attached"):TEXT("detached");
        }else if(same(event->type,"button.press")){
            if(event->field_count!=2||!text_is(event,"panel","controls")||!text_is(event,"node","trigger")){
                observed=TEXT("foreign-button"); /* Make unintended dispatch externally observable. */
            }else{
                observed=TEXT("button");
                const DomiroFrameActionRequest action={TEXT("follow"),0,0};
                if(step->stage_action(step->write_context,&action)!=DOMIRO_FRAME_OK)return DOMIRO_FRAME_CALLBACK_FAILED;
            }
        }else if(same(event->type,"panel.shown")||same(event->type,"panel.hidden")){
            if(event->field_count!=1||!text_is(event,"panel","controls"))return 1;
            observed=same(event->type,"panel.shown")?TEXT("shown"):TEXT("hidden");
        }else return 1;
        DomiroFrameActionArg arg={TEXT("observed"),DOMIRO_FRAME_ACTION_STRING,{0}};
        arg.value.string=observed;
        DomiroFrameEvent out={TEXT("fixture.native"),&arg,1};
        if(step->publish_event(step->write_context,&out)!=DOMIRO_FRAME_OK)return 1;
        out.type=TEXT("fixture.seed");
        if(step->publish_event(step->write_context,&out)==DOMIRO_FRAME_OK)return 1;
        if(rollback)return DOMIRO_FRAME_CALLBACK_FAILED;
    }
    return DOMIRO_FRAME_OK;
}
const DomiroFrameModuleApi* DOMIRO_FRAME_CALL domiro_frame_behavior_query(uint32_t requested) {
    static const DomiroFrameModuleApi api={DOMIRO_FRAME_ABI_VERSION,sizeof(DomiroFrameModuleApi),mount,tick,unmount};
    return requested==DOMIRO_FRAME_ABI_VERSION?&api:0;
}
