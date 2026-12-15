#include "domiro_behavior.h"
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
int wmain(int argc, wchar_t **argv) {
    if (argc != 2) return 2;
    HMODULE library = LoadLibraryExW(argv[1], NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!library) { fprintf(stderr, "could not load library: %lu\n", (unsigned long)GetLastError()); return 1; }
    FARPROC symbol = GetProcAddress(library, DOMIRO_BEHAVIOR_ENTRY);
#else
#include <dlfcn.h>
int main(int argc, char **argv) {
    if (argc != 2 || argv[1][0] != '/') return 2;
    void *library = dlopen(argv[1], RTLD_LOCAL | RTLD_NOW);
    if (!library) { fprintf(stderr, "could not load library: %s\n", dlerror()); return 1; }
    void *symbol = dlsym(library, DOMIRO_BEHAVIOR_ENTRY);
#endif
    DomiroBehaviorQueryV1 query = NULL;
    if (symbol && sizeof(query) == sizeof(symbol)) memcpy(&query, &symbol, sizeof(query));
    int result = 1;
    if (query) {
        const DomiroBehaviorV1 *api = query();
        if (api && api->size >= sizeof(*api) && api->version == DOMIRO_BEHAVIOR_ABI_VERSION &&
            api->create && api->step && api->destroy) {
            void *a = api->create(5);
            void *b = api->create(100);
            int32_t next;
            if (a && b && api->step(a, 7, &next) == 0 && next == 12 &&
                api->step(b, -1, &next) == 0 && next == 99 && api->step(a, 1, &next) == 0 && next == 13) result = 0;
            if (a) api->destroy(a);
            if (b) api->destroy(b);
        }
    }
    if (result) fputs("library failed the Domiro behavior ABI counter smoke\n", stderr);
#if defined(_WIN32)
    FreeLibrary(library);
#else
    dlclose(library);
#endif
    if (!result) puts("Domiro behavior ABI 1: isolated counter instances verified");
    return result;
}
