// Keep the pinned upstream sources unchanged. QuickJS-ng exposes execution,
// but not disposal, of pending jobs. A rejected synchronous listener cannot
// run these jobs, or leave them queued for an unrelated listener.
#include "vendor/quickjs-ng/quickjs.c"

void domiro_discard_jobs(JSRuntime *rt)
{
    while (!list_empty(&rt->job_list)) {
        JSJobEntry *job = list_entry(rt->job_list.next, JSJobEntry, link);
        list_del(&job->link);
        for (int i = 0; i < job->argc; ++i)
            JS_FreeValueRT(rt, job->argv[i]);
        js_free_rt(rt, job);
    }
}
