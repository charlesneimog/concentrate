// Called once, before worker threads start. Only load trusted native code.
// No current-directory search and no module paths supplied by clients.
static int valid_plugin(const CtTool *t) {
    if (!t || !t->name || !*t->name || !t->description || !*t->description || !t->execute ||
        strlen(t->name) > 64 ||
        strspn(t->name, "abcdefghijklmnopqrstuvwxyz0123456789_") != strlen(t->name))
        return 0;
    for (int i = 0; i < registry_count; ++i)
        if (!strcmp(t->name, registry[i]->name))
            return 0;
    for (const ToolField *f = t->fields; f && f->name; ++f) {
        if (!*f->name || f->min > f->max ||
            (f->type != json_type_string && f->type != json_type_int) ||
            (f->type == json_type_string && f->min < 1))
            return 0;
        for (const ToolField *other = t->fields; other < f; ++other)
            if (!strcmp(f->name, other->name))
                return 0;
    }
    return 1;
}

static void load_plugins(void) {
    char dir[PATH_MAX], path[PATH_MAX];
    const char *override = getenv("CONCENTRATE_TOOL_DIR");
    if (override) {
        if (*override != '/' || strlen(override) >= sizeof dir)
            return;
        strcpy(dir, override);
    } else {
        ssize_t n = readlink("/proc/self/exe", path, sizeof path - 1);
        if (n < 1)
            return;
        path[n] = 0;
        char *slash = strrchr(path, '/');
        if (!slash)
            return;
        *slash = 0;
        const char *suffix = "/../lib/concentrate/tools";
        if (strlen(path) + strlen(suffix) >= sizeof dir)
            return;
        strcpy(dir, path);
        strcat(dir, "/tools");
        if (access(dir, R_OK)) {
            strcpy(dir, path);
            strcat(dir, suffix);
        }
    }
    struct dirent **entries = NULL;
    int n = scandir(dir, &entries, NULL, alphasort);
    for (int i = 0; i < n; ++i) {
        const char *name = entries[i]->d_name;
        const char *ext = strrchr(name, '.');
        int ok = ext && !strcmp(ext, ".so") && registry_count < CAPACITY &&
                 snprintf(path, sizeof path, "%s/%s", dir, name) < (int)sizeof path;
        free(entries[i]);
        if (!ok)
            continue;
        void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (!handle) {
            fprintf(stderr, "Cannot attach tool: %s\n", dlerror());
            continue;
        }
        const CtTool *(*entry)(void) = dlsym(handle, "concentrate_tool_v1");
        const CtTool *tool = entry ? entry() : NULL;
        if (!valid_plugin(tool) || (tool->init && !tool->init())) {
            fprintf(stderr, "Invalid, duplicate or unavailable tool: %s\n", path);
            dlclose(handle);
            continue;
        }
        modules[registry_count] = handle;
        registry[registry_count++] = tool;
    }
    free(entries);
}
int tools_is_plugin(const char *name) {
    for (int i = FIRST_PLUGIN; i < registry_count; ++i)
        if (!strcmp(registry[i]->name, name))
            return 1;
    return 0;
}
