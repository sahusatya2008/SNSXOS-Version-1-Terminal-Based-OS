#include "common.h"
#include "efi.h"
#include "string.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FS_PATH_MAX 96
#define FS_MAX_ENTRIES 160
#define FS_MAX_FILE_SIZE 16384
#define SHELL_INPUT_MAX 256
#define SHELL_ARG_MAX 16
#define FILE_MANAGER_VIEW_MAX 48

enum {
    ARM_FS_TEXT = 1,
    ARM_FS_DIR = 2
};

typedef struct arm_fs_entry {
    char path[FS_PATH_MAX];
    uint8_t data[FS_MAX_FILE_SIZE];
    size_t size;
    uint32_t type;
} arm_fs_entry_t;

typedef struct calc_state {
    const char *cursor;
    bool ok;
} calc_state_t;

static EFI_SYSTEM_TABLE *g_st;
static arm_fs_entry_t g_fs[FS_MAX_ENTRIES];
static size_t g_fs_count;
static char g_cwd[FS_PATH_MAX] = "/home";

static size_t fs_list(const char *directory, arm_fs_entry_t **results, size_t max_results);
static void command_ls(const char *path);
static void command_about(void);

void __chkstk(void) {
}

static void console_write_utf16(const CHAR16 *text) {
    g_st->con_out->output_string(g_st->con_out, text);
}

static void console_write(const char *text) {
    CHAR16 buffer[512];
    size_t out = 0;

    while (*text != '\0') {
        char ch = *text++;
        if (ch == '\n') {
            if (out + 2 >= ARRAY_SIZE(buffer)) {
                buffer[out] = 0;
                console_write_utf16(buffer);
                out = 0;
            }
            buffer[out++] = '\r';
            buffer[out++] = '\n';
        } else {
            if (out + 1 >= ARRAY_SIZE(buffer)) {
                buffer[out] = 0;
                console_write_utf16(buffer);
                out = 0;
            }
            buffer[out++] = (CHAR16)(unsigned char)ch;
        }
    }

    buffer[out] = 0;
    console_write_utf16(buffer);
}

static void console_writeline(const char *text) {
    console_write(text);
    console_write("\n");
}

static void console_putchar(char ch) {
    CHAR16 buffer[3];
    if (ch == '\n') {
        buffer[0] = '\r';
        buffer[1] = '\n';
        buffer[2] = 0;
    } else {
        buffer[0] = (CHAR16)(unsigned char)ch;
        buffer[1] = 0;
    }
    console_write_utf16(buffer);
}

static void console_set_color(uint8_t fg, uint8_t bg) {
    g_st->con_out->set_attribute(g_st->con_out, EFI_TEXT_ATTR(fg, bg));
}

static void console_clear(void) {
    g_st->con_out->clear_screen(g_st->con_out);
}

static void console_backspace(void) {
    console_putchar('\b');
    console_putchar(' ');
    console_putchar('\b');
}

static void console_write_dec(uint32_t value) {
    char buffer[16];
    u32_to_dec(value, buffer);
    console_write(buffer);
}

static void console_write_signed(int32_t value) {
    if (value < 0) {
        uint32_t magnitude = (uint32_t)(-(value + 1)) + 1u;
        console_putchar('-');
        console_write_dec(magnitude);
        return;
    }
    console_write_dec((uint32_t)value);
}

static void line_read(char *buffer, size_t limit) {
    size_t len = 0;

    while (1) {
        EFI_INPUT_KEY key;
        EFI_STATUS status = g_st->con_in->read_key_stroke(g_st->con_in, &key);
        if (status == EFI_NOT_READY) {
            continue;
        }
        if (status != EFI_SUCCESS) {
            continue;
        }

        if (key.unicode_char == '\r') {
            console_write("\n");
            break;
        }
        if (key.unicode_char == '\b') {
            if (len > 0) {
                --len;
                console_backspace();
            }
            continue;
        }
        if (key.unicode_char < 32 || key.unicode_char > 126) {
            continue;
        }
        if (len + 1 >= limit) {
            continue;
        }

        buffer[len++] = (char)key.unicode_char;
        console_putchar((char)key.unicode_char);
    }

    buffer[len] = '\0';
}

static void strcopy_limit(char *dst, const char *src, size_t limit) {
    size_t i = 0;
    if (limit == 0) {
        return;
    }
    while (src[i] != '\0' && i + 1 < limit) {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

static bool text_contains(const char *text, const char *needle) {
    size_t needle_len;
    if (needle == NULL || needle[0] == '\0') {
        return true;
    }
    needle_len = strlen(needle);
    while (*text != '\0') {
        if (strncmp(text, needle, needle_len) == 0) {
            return true;
        }
        ++text;
    }
    return false;
}

static size_t shell_tokenize(char *line, char **argv, size_t max_args) {
    size_t argc = 0;
    char *cursor = line;

    while (*cursor != '\0' && argc < max_args) {
        while (isspace(*cursor)) {
            ++cursor;
        }
        if (*cursor == '\0') {
            break;
        }
        argv[argc++] = cursor;
        while (*cursor != '\0' && !isspace(*cursor)) {
            ++cursor;
        }
        if (*cursor == '\0') {
            break;
        }
        *cursor++ = '\0';
    }
    return argc;
}

static void shell_join_args(size_t start, size_t argc, char **argv, char *output, size_t limit) {
    size_t out = 0;
    output[0] = '\0';
    for (size_t i = start; i < argc; ++i) {
        size_t j = 0;
        if (i > start && out + 1 < limit) {
            output[out++] = ' ';
        }
        while (argv[i][j] != '\0' && out + 1 < limit) {
            output[out++] = argv[i][j++];
        }
    }
    output[out] = '\0';
}

static void wait_for_enter(const char *message) {
    char temp[4];
    if (message != NULL) {
        console_writeline(message);
    }
    console_write("Press Enter to continue...");
    line_read(temp, sizeof(temp));
}

static const char *path_basename(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash == NULL ? path : slash + 1;
}

static void parent_directory(char *path) {
    char *slash;
    if (strcmp(path, "/") == 0) {
        return;
    }
    slash = strrchr(path, '/');
    if (slash == path) {
        path[1] = '\0';
    } else if (slash != NULL) {
        *slash = '\0';
    }
}

static void resolve_path_from(const char *cwd, const char *input, char *output) {
    char raw[FS_PATH_MAX];
    char components[16][FS_PATH_MAX];
    size_t depth = 0;
    size_t i = 0;
    size_t out = 0;

    if (input == NULL || input[0] == '\0') {
        strcopy_limit(output, cwd, FS_PATH_MAX);
        return;
    }

    memset(raw, 0, sizeof(raw));
    if (input[0] == '/') {
        strcopy_limit(raw, input, sizeof(raw));
    } else if (strcmp(cwd, "/") == 0) {
        raw[0] = '/';
        raw[1] = '\0';
        strcat(raw, input);
    } else {
        strcopy_limit(raw, cwd, sizeof(raw));
        if (strlen(raw) + 1 < sizeof(raw)) {
            strcat(raw, "/");
        }
        if (strlen(raw) + strlen(input) + 1 < sizeof(raw)) {
            strcat(raw, input);
        }
    }

    while (raw[i] != '\0') {
        char token[FS_PATH_MAX];
        size_t token_len = 0;

        while (raw[i] == '/') {
            ++i;
        }
        if (raw[i] == '\0') {
            break;
        }
        while (raw[i] != '\0' && raw[i] != '/' && token_len + 1 < sizeof(token)) {
            token[token_len++] = raw[i++];
        }
        token[token_len] = '\0';

        if (strcmp(token, ".") == 0 || token_len == 0) {
            continue;
        }
        if (strcmp(token, "..") == 0) {
            if (depth > 0) {
                --depth;
            }
            continue;
        }
        if (depth < ARRAY_SIZE(components)) {
            strcopy_limit(components[depth++], token, FS_PATH_MAX);
        }
    }

    output[out++] = '/';
    if (depth == 0) {
        output[out] = '\0';
        return;
    }
    for (size_t component = 0; component < depth; ++component) {
        size_t j = 0;
        while (components[component][j] != '\0' && out + 1 < FS_PATH_MAX) {
            output[out++] = components[component][j++];
        }
        if (component + 1 < depth && out + 1 < FS_PATH_MAX) {
            output[out++] = '/';
        }
    }
    output[out] = '\0';
}

static void resolve_path(const char *input, char *output) {
    resolve_path_from(g_cwd, input, output);
}

static arm_fs_entry_t *fs_find(const char *path) {
    for (size_t i = 0; i < g_fs_count; ++i) {
        if (strcmp(g_fs[i].path, path) == 0) {
            return &g_fs[i];
        }
    }
    return NULL;
}

static bool fs_parent_exists(const char *path) {
    char parent[FS_PATH_MAX];
    strcopy_limit(parent, path, sizeof(parent));
    parent_directory(parent);
    if (strcmp(parent, "") == 0 || strcmp(parent, "/") == 0) {
        return true;
    }
    arm_fs_entry_t *entry = fs_find(parent);
    return entry != NULL && entry->type == ARM_FS_DIR;
}

static bool fs_has_children(const char *path) {
    size_t len = strlen(path);
    if (strcmp(path, "/") == 0) {
        return g_fs_count > 0;
    }
    for (size_t i = 0; i < g_fs_count; ++i) {
        if (strncmp(g_fs[i].path, path, len) == 0 && g_fs[i].path[len] == '/') {
            return true;
        }
    }
    return false;
}

static size_t fs_count_children(const char *path) {
    arm_fs_entry_t *entries[FILE_MANAGER_VIEW_MAX];
    return fs_list(path, entries, ARRAY_SIZE(entries));
}

static bool fs_push(const char *path, uint32_t type) {
    if (g_fs_count >= FS_MAX_ENTRIES || strlen(path) + 1 > FS_PATH_MAX) {
        return false;
    }
    memset(&g_fs[g_fs_count], 0, sizeof(g_fs[g_fs_count]));
    strcopy_limit(g_fs[g_fs_count].path, path, FS_PATH_MAX);
    g_fs[g_fs_count].type = type;
    ++g_fs_count;
    return true;
}

static bool fs_write(const char *path, const uint8_t *data, size_t size, uint32_t type) {
    arm_fs_entry_t *entry;
    if (path == NULL || path[0] != '/' || size > FS_MAX_FILE_SIZE || type == ARM_FS_DIR) {
        return false;
    }
    entry = fs_find(path);
    if (entry != NULL) {
        if (entry->type == ARM_FS_DIR) {
            return false;
        }
        memset(entry->data, 0, sizeof(entry->data));
        if (size > 0) {
            memcpy(entry->data, data, size);
        }
        entry->size = size;
        entry->type = type;
        return true;
    }
    if (!fs_parent_exists(path) || !fs_push(path, type)) {
        return false;
    }
    if (size > 0) {
        memcpy(g_fs[g_fs_count - 1].data, data, size);
    }
    g_fs[g_fs_count - 1].size = size;
    return true;
}

static bool fs_mkdir(const char *path) {
    arm_fs_entry_t *entry;
    if (path == NULL || path[0] != '/' || strcmp(path, "/") == 0) {
        return false;
    }
    entry = fs_find(path);
    if (entry != NULL) {
        return entry->type == ARM_FS_DIR;
    }
    if (!fs_parent_exists(path)) {
        return false;
    }
    return fs_push(path, ARM_FS_DIR);
}

static bool fs_remove(const char *path) {
    if (path == NULL || path[0] != '/' || strcmp(path, "/") == 0) {
        return false;
    }
    for (size_t i = 0; i < g_fs_count; ++i) {
        if (strcmp(g_fs[i].path, path) == 0) {
            if (g_fs[i].type == ARM_FS_DIR && fs_has_children(path)) {
                return false;
            }
            for (size_t j = i + 1; j < g_fs_count; ++j) {
                g_fs[j - 1] = g_fs[j];
            }
            --g_fs_count;
            return true;
        }
    }
    return false;
}

static bool fs_copy(const char *source, const char *destination) {
    arm_fs_entry_t *src = fs_find(source);
    if (src == NULL || src->type == ARM_FS_DIR || fs_find(destination) != NULL) {
        return false;
    }
    return fs_write(destination, src->data, src->size, src->type);
}

static bool fs_move(const char *source, const char *destination) {
    size_t source_len;
    arm_fs_entry_t *src = fs_find(source);
    if (src == NULL || fs_find(destination) != NULL || !fs_parent_exists(destination)) {
        return false;
    }
    source_len = strlen(source);
    if (src->type == ARM_FS_DIR &&
        strncmp(destination, source, source_len) == 0 &&
        destination[source_len] == '/') {
        return false;
    }
    for (size_t i = 0; i < g_fs_count; ++i) {
        if (strcmp(g_fs[i].path, source) == 0 ||
            (strncmp(g_fs[i].path, source, source_len) == 0 && g_fs[i].path[source_len] == '/')) {
            char suffix[FS_PATH_MAX];
            strcopy_limit(suffix, g_fs[i].path + source_len, sizeof(suffix));
            strcopy_limit(g_fs[i].path, destination, sizeof(g_fs[i].path));
            if (suffix[0] != '\0') {
                strcat(g_fs[i].path, suffix);
            }
        }
    }
    return true;
}

static bool fs_append_line(const char *path, const char *text) {
    uint8_t buffer[FS_MAX_FILE_SIZE];
    size_t length = 0;
    size_t text_len = strlen(text);
    arm_fs_entry_t *entry = fs_find(path);

    memset(buffer, 0, sizeof(buffer));
    if (entry != NULL) {
        if (entry->type == ARM_FS_DIR) {
            return false;
        }
        memcpy(buffer, entry->data, entry->size);
        length = entry->size;
    } else if (!fs_parent_exists(path)) {
        return false;
    }

    if (length > 0 && buffer[length - 1] != '\n') {
        if (length + 1 >= sizeof(buffer)) {
            return false;
        }
        buffer[length++] = '\n';
    }
    if (length + text_len + 1 > sizeof(buffer)) {
        return false;
    }
    memcpy(buffer + length, text, text_len);
    length += text_len;
    buffer[length++] = '\n';
    return fs_write(path, buffer, length, ARM_FS_TEXT);
}

static size_t fs_list(const char *directory, arm_fs_entry_t **results, size_t max_results) {
    size_t count = 0;
    size_t dir_len = strlen(directory);
    for (size_t i = 0; i < g_fs_count && count < max_results; ++i) {
        const char *path = g_fs[i].path;
        if (strcmp(directory, "/") == 0) {
            const char *tail = path + 1;
            if (strchr(tail, '/') == NULL) {
                results[count++] = &g_fs[i];
            }
        } else if (strncmp(path, directory, dir_len) == 0 && path[dir_len] == '/') {
            const char *tail = path + dir_len + 1;
            if (strchr(tail, '/') == NULL) {
                results[count++] = &g_fs[i];
            }
        }
    }
    return count;
}

static void fs_seed(void) {
    static const char welcome[] =
        "Welcome to SNSX ARM64 for VirtualBox.\n"
        "This is the Apple Silicon compatible live OS image.\n"
        "Open the launcher at boot, or type launcher from the shell.\n";
    static const char readme[] =
        "SNSX ARM64 VirtualBox edition\n"
        "Built as a UEFI AArch64 live operating system for Apple Silicon hosts.\n"
        "Core features: launcher UI, shell, writable RAM filesystem, calculator,\n"
        "text editor, file manager, and in-OS setup guides.\n";
    static const char vbox[] =
        "SNSX VirtualBox quick guide\n"
        "1. Build SNSX-VBox-ARM64.iso.\n"
        "2. Create a new ARM64 VM in VirtualBox.\n"
        "3. Leave EFI enabled.\n"
        "4. Attach the ISO as the optical disk.\n"
        "5. Start the VM and choose the optical boot entry if firmware asks.\n";
    static const char quickstart[] =
        "SNSX quick start\n"
        "================\n"
        "help                 list shell commands\n"
        "launcher             open the menu-style UI\n"
        "files                open the file manager\n"
        "calc 7*(8+1)         run the calculator\n"
        "edit /home/NOTES.TXT open the editor\n"
        "open /docs/INSTALL.TXT  read bundled guides\n";
    static const char install[] =
        "SNSX on VirtualBox (Apple Silicon)\n"
        "==================================\n"
        "1. Run: make vbox-arm64\n"
        "2. Optional one-command setup: make virtualbox-vm VM_NAME=SNSX\n"
        "3. In VirtualBox, use an ARM64 guest. Old x86 VMs will not boot on Apple Silicon.\n"
        "4. EFI must stay enabled.\n"
        "5. Attach SNSX-VBox-ARM64.iso and start the VM.\n";
    static const char commands[] =
        "SNSX command groups\n"
        "===================\n"
        "Navigation: pwd, ls, tree, cd, open, find, stat\n"
        "Files: touch, new, write, append, mkdir, rm, cp, mv\n"
        "Apps: launcher, files, calc, edit, guide, about\n";
    static const char notes[] =
        "SNSX Notes\n"
        "==========\n"
        "This text file can be edited from the live shell.\n";
    static const char journal[] =
        "SNSX Journal\n"
        "============\n"
        "Use append /home/JOURNAL.TXT your text here\n"
        "to keep a running boot-session log.\n";
    static const char demo[] =
        "SNSX Project Notes\n"
        "==================\n"
        "This workspace is bundled to demonstrate directories,\n"
        "text editing, and file management inside SNSX.\n";

    g_fs_count = 0;
    fs_mkdir("/docs");
    fs_mkdir("/home");
    fs_mkdir("/projects");
    fs_mkdir("/tmp");
    fs_write("/README.TXT", (const uint8_t *)readme, sizeof(readme) - 1, ARM_FS_TEXT);
    fs_write("/docs/VBOX.TXT", (const uint8_t *)vbox, sizeof(vbox) - 1, ARM_FS_TEXT);
    fs_write("/docs/QUICKSTART.TXT", (const uint8_t *)quickstart, sizeof(quickstart) - 1, ARM_FS_TEXT);
    fs_write("/docs/INSTALL.TXT", (const uint8_t *)install, sizeof(install) - 1, ARM_FS_TEXT);
    fs_write("/docs/COMMANDS.TXT", (const uint8_t *)commands, sizeof(commands) - 1, ARM_FS_TEXT);
    fs_write("/home/WELCOME.TXT", (const uint8_t *)welcome, sizeof(welcome) - 1, ARM_FS_TEXT);
    fs_write("/home/NOTES.TXT", (const uint8_t *)notes, sizeof(notes) - 1, ARM_FS_TEXT);
    fs_write("/home/JOURNAL.TXT", (const uint8_t *)journal, sizeof(journal) - 1, ARM_FS_TEXT);
    fs_write("/projects/DEMO.TXT", (const uint8_t *)demo, sizeof(demo) - 1, ARM_FS_TEXT);
}

static void shell_print_entry(arm_fs_entry_t *entry) {
    const char *name = path_basename(entry->path);
    if (entry->type == ARM_FS_DIR) {
        console_set_color(EFI_LIGHTCYAN, EFI_BLACK);
        console_write(name);
        console_write("/");
        console_set_color(EFI_WHITE, EFI_BLACK);
        console_writeline("  <dir>");
    } else {
        console_write(name);
        console_write("  ");
        console_write_dec((uint32_t)entry->size);
        console_writeline(" bytes  text");
    }
}

static void view_text(const char *path) {
    arm_fs_entry_t *entry = fs_find(path);
    console_clear();
    if (entry == NULL) {
        console_writeline("Path not found.");
        wait_for_enter(NULL);
        return;
    }
    console_set_color(EFI_LIGHTCYAN, EFI_BLACK);
    console_write("SNSX Viewer: ");
    console_set_color(EFI_WHITE, EFI_BLACK);
    console_writeline(path);
    console_writeline("");
    if (entry->type == ARM_FS_DIR) {
        console_writeline("This path is a directory.");
    } else {
        for (size_t i = 0; i < entry->size; ++i) {
            console_putchar((char)entry->data[i]);
        }
        if (entry->size == 0 || entry->data[entry->size - 1] != '\n') {
            console_putchar('\n');
        }
    }
    wait_for_enter(NULL);
}

static int32_t calc_parse_expr(calc_state_t *state);

static void calc_skip(calc_state_t *state) {
    while (isspace(*state->cursor)) {
        ++state->cursor;
    }
}

static int32_t calc_parse_factor(calc_state_t *state) {
    int32_t value = 0;
    bool negative = false;
    calc_skip(state);
    while (*state->cursor == '+' || *state->cursor == '-') {
        if (*state->cursor == '-') {
            negative = !negative;
        }
        ++state->cursor;
        calc_skip(state);
    }
    if (*state->cursor == '(') {
        ++state->cursor;
        value = calc_parse_expr(state);
        calc_skip(state);
        if (*state->cursor != ')') {
            state->ok = false;
            return 0;
        }
        ++state->cursor;
        return negative ? -value : value;
    }
    if (*state->cursor < '0' || *state->cursor > '9') {
        state->ok = false;
        return 0;
    }
    while (*state->cursor >= '0' && *state->cursor <= '9') {
        value = value * 10 + (*state->cursor - '0');
        ++state->cursor;
    }
    return negative ? -value : value;
}

static int32_t calc_parse_term(calc_state_t *state) {
    int32_t value = calc_parse_factor(state);
    while (state->ok) {
        int32_t rhs;
        calc_skip(state);
        if (*state->cursor != '*' && *state->cursor != '/') {
            break;
        }
        char op = *state->cursor++;
        rhs = calc_parse_factor(state);
        if (!state->ok) {
            return 0;
        }
        if (op == '*') {
            value *= rhs;
        } else {
            if (rhs == 0) {
                state->ok = false;
                return 0;
            }
            value /= rhs;
        }
    }
    return value;
}

static int32_t calc_parse_expr(calc_state_t *state) {
    int32_t value = calc_parse_term(state);
    while (state->ok) {
        int32_t rhs;
        calc_skip(state);
        if (*state->cursor != '+' && *state->cursor != '-') {
            break;
        }
        char op = *state->cursor++;
        rhs = calc_parse_term(state);
        if (!state->ok) {
            return 0;
        }
        if (op == '+') {
            value += rhs;
        } else {
            value -= rhs;
        }
    }
    return value;
}

static bool calc_eval(const char *expr, int32_t *result) {
    calc_state_t state;
    state.cursor = expr;
    state.ok = true;
    *result = calc_parse_expr(&state);
    calc_skip(&state);
    return state.ok && *state.cursor == '\0';
}

static void app_calc(size_t argc, char **argv) {
    char line[SHELL_INPUT_MAX];
    if (argc > 1) {
        int32_t result;
        shell_join_args(1, argc, argv, line, sizeof(line));
        if (!calc_eval(line, &result)) {
            console_writeline("Invalid expression.");
            return;
        }
        console_write("Result: ");
        console_write_signed(result);
        console_writeline("");
        return;
    }
    console_writeline("SNSX Calculator. Type an expression or 'exit'.");
    while (1) {
        console_set_color(EFI_LIGHTCYAN, EFI_BLACK);
        console_write("calc");
        console_set_color(EFI_WHITE, EFI_BLACK);
        console_write("> ");
        line_read(line, sizeof(line));
        if (strcmp(line, "exit") == 0 || strcmp(line, "quit") == 0) {
            return;
        }
        if (line[0] == '\0') {
            continue;
        }
        int32_t result;
        if (!calc_eval(line, &result)) {
            console_writeline("Invalid expression.");
            continue;
        }
        console_write("= ");
        console_write_signed(result);
        console_writeline("");
    }
}

static void app_edit(const char *path) {
    char buffer[FS_MAX_FILE_SIZE];
    char line[SHELL_INPUT_MAX];
    size_t length = 0;
    arm_fs_entry_t *entry = fs_find(path);

    memset(buffer, 0, sizeof(buffer));
    if (entry != NULL) {
        if (entry->type == ARM_FS_DIR) {
            console_writeline("Cannot edit a directory.");
            return;
        }
        memcpy(buffer, entry->data, entry->size);
        length = entry->size;
    }

    console_clear();
    console_set_color(EFI_LIGHTCYAN, EFI_BLACK);
    console_write("SNSX Editor: ");
    console_set_color(EFI_WHITE, EFI_BLACK);
    console_writeline(path);
    console_writeline("Commands: .save  .quit  .show  .clear  .help");
    console_writeline("");

    while (1) {
        console_set_color(EFI_LIGHTGREEN, EFI_BLACK);
        console_write("edit");
        console_set_color(EFI_WHITE, EFI_BLACK);
        console_write("> ");
        line_read(line, sizeof(line));

        if (strcmp(line, ".help") == 0) {
            console_writeline(".save save and leave");
            console_writeline(".quit leave without saving");
            console_writeline(".show show current buffer");
            console_writeline(".clear clear the buffer");
            continue;
        }
        if (strcmp(line, ".quit") == 0) {
            console_writeline("Editor closed without saving.");
            return;
        }
        if (strcmp(line, ".clear") == 0) {
            memset(buffer, 0, sizeof(buffer));
            length = 0;
            console_writeline("Buffer cleared.");
            continue;
        }
        if (strcmp(line, ".show") == 0) {
            console_writeline("-----");
            if (length == 0) {
                console_writeline("<empty>");
            } else {
                for (size_t i = 0; i < length; ++i) {
                    console_putchar((char)buffer[i]);
                }
                if (buffer[length - 1] != '\n') {
                    console_putchar('\n');
                }
            }
            console_writeline("-----");
            continue;
        }
        if (strcmp(line, ".save") == 0) {
            if (!fs_write(path, (const uint8_t *)buffer, length, ARM_FS_TEXT)) {
                console_writeline("Save failed.");
                continue;
            }
            console_writeline("File saved.");
            return;
        }
        {
            size_t line_len = strlen(line);
            if (length + line_len + 1 >= sizeof(buffer)) {
                console_writeline("Editor buffer full.");
                continue;
            }
            memcpy(buffer + length, line, line_len);
            length += line_len;
            buffer[length++] = '\n';
        }
    }
}

static bool parse_index(const char *text, size_t max_count, size_t *index) {
    int parsed = atoi(text);
    if (parsed <= 0 || (size_t)parsed > max_count) {
        return false;
    }
    *index = (size_t)parsed - 1;
    return true;
}

static void app_files(void) {
    char cwd[FS_PATH_MAX];
    char line[SHELL_INPUT_MAX];
    char *argv[SHELL_ARG_MAX];
    arm_fs_entry_t *entries[FILE_MANAGER_VIEW_MAX];

    strcopy_limit(cwd, g_cwd, sizeof(cwd));
    while (1) {
        console_clear();
        console_set_color(EFI_LIGHTCYAN, EFI_BLACK);
        console_writeline("SNSX File Manager");
        console_set_color(EFI_WHITE, EFI_BLACK);
        console_write("Directory: ");
        console_writeline(cwd);
        console_writeline("");
        size_t count = fs_list(cwd, entries, ARRAY_SIZE(entries));
        if (count == 0) {
            console_writeline("<empty>");
        } else {
            for (size_t i = 0; i < count; ++i) {
                console_write_dec((uint32_t)(i + 1));
                console_write(". ");
                shell_print_entry(entries[i]);
            }
        }
        console_writeline("");
        console_writeline("Commands: open N, edit N, cd N, del N, mkdir NAME, new NAME, ren N NAME, copy N NAME, up, quit");
        console_set_color(EFI_LIGHTGREEN, EFI_BLACK);
        console_write("files");
        console_set_color(EFI_WHITE, EFI_BLACK);
        console_write("> ");
        line_read(line, sizeof(line));

        size_t argc = shell_tokenize(line, argv, ARRAY_SIZE(argv));
        if (argc == 0) {
            continue;
        }
        if (strcmp(argv[0], "quit") == 0 || strcmp(argv[0], "exit") == 0) {
            strcopy_limit(g_cwd, cwd, sizeof(g_cwd));
            return;
        }
        if (strcmp(argv[0], "up") == 0) {
            parent_directory(cwd);
            continue;
        }
        if (argc < 2) {
            wait_for_enter("More input is needed for that command.");
            continue;
        }

        size_t index = 0;
        if ((strcmp(argv[0], "open") == 0 || strcmp(argv[0], "edit") == 0 || strcmp(argv[0], "cd") == 0 ||
             strcmp(argv[0], "del") == 0 || strcmp(argv[0], "ren") == 0 || strcmp(argv[0], "copy") == 0) &&
            !parse_index(argv[1], count, &index)) {
            wait_for_enter("Invalid entry number.");
            continue;
        }

        if (strcmp(argv[0], "open") == 0) {
            if (entries[index]->type == ARM_FS_DIR) {
                strcopy_limit(cwd, entries[index]->path, sizeof(cwd));
            } else {
                view_text(entries[index]->path);
            }
            continue;
        }
        if (strcmp(argv[0], "edit") == 0) {
            app_edit(entries[index]->path);
            continue;
        }
        if (strcmp(argv[0], "cd") == 0) {
            if (entries[index]->type != ARM_FS_DIR) {
                wait_for_enter("That entry is not a directory.");
            } else {
                strcopy_limit(cwd, entries[index]->path, sizeof(cwd));
            }
            continue;
        }
        if (strcmp(argv[0], "del") == 0) {
            if (!fs_remove(entries[index]->path)) {
                wait_for_enter("Delete failed. Directories must be empty.");
            }
            continue;
        }
        if (strcmp(argv[0], "mkdir") == 0) {
            char path[FS_PATH_MAX];
            resolve_path_from(cwd, argv[1], path);
            if (!fs_mkdir(path)) {
                wait_for_enter("Directory creation failed.");
            }
            continue;
        }
        if (strcmp(argv[0], "new") == 0) {
            char path[FS_PATH_MAX];
            resolve_path_from(cwd, argv[1], path);
            if (!fs_write(path, (const uint8_t *)"", 0, ARM_FS_TEXT)) {
                wait_for_enter("File creation failed.");
            } else {
                app_edit(path);
            }
            continue;
        }
        if (strcmp(argv[0], "ren") == 0 || strcmp(argv[0], "copy") == 0) {
            char source[FS_PATH_MAX];
            char destination[FS_PATH_MAX];
            char parent[FS_PATH_MAX];
            if (argc < 3) {
                wait_for_enter("A new name is required.");
                continue;
            }
            strcopy_limit(source, entries[index]->path, sizeof(source));
            strcopy_limit(parent, source, sizeof(parent));
            parent_directory(parent);
            if (strcmp(parent, "/") == 0) {
                strcopy_limit(destination, "/", sizeof(destination));
                strcat(destination, argv[2]);
            } else {
                strcopy_limit(destination, parent, sizeof(destination));
                strcat(destination, "/");
                strcat(destination, argv[2]);
            }
            if (strcmp(argv[0], "ren") == 0) {
                if (!fs_move(source, destination)) {
                    wait_for_enter("Rename failed.");
                }
            } else {
                if (!fs_copy(source, destination)) {
                    wait_for_enter("Copy failed.");
                }
            }
            continue;
        }
        wait_for_enter("Unknown file manager command.");
    }
}

static void app_launcher(void) {
    char line[SHELL_INPUT_MAX];

    while (1) {
        console_clear();
        console_set_color(EFI_LIGHTCYAN, EFI_BLACK);
        console_writeline("SNSX Launcher");
        console_set_color(EFI_WHITE, EFI_BLACK);
        console_writeline("1. File manager");
        console_writeline("2. Calculator");
        console_writeline("3. Notes editor");
        console_writeline("4. Quick start guide");
        console_writeline("5. VirtualBox install guide");
        console_writeline("6. System information");
        console_writeline("7. Enter shell");
        console_writeline("");
        console_writeline("Press Enter for the shell, or choose an item number.");
        console_set_color(EFI_LIGHTGREEN, EFI_BLACK);
        console_write("launcher");
        console_set_color(EFI_WHITE, EFI_BLACK);
        console_write("> ");
        line_read(line, sizeof(line));

        if (line[0] == '\0' || strcmp(line, "7") == 0 || strcmp(line, "shell") == 0 ||
            strcmp(line, "quit") == 0 || strcmp(line, "exit") == 0) {
            return;
        }
        if (strcmp(line, "1") == 0 || strcmp(line, "files") == 0) {
            app_files();
            continue;
        }
        if (strcmp(line, "2") == 0 || strcmp(line, "calc") == 0) {
            app_calc(0, NULL);
            continue;
        }
        if (strcmp(line, "3") == 0 || strcmp(line, "edit") == 0 || strcmp(line, "notes") == 0) {
            app_edit("/home/NOTES.TXT");
            continue;
        }
        if (strcmp(line, "4") == 0 || strcmp(line, "quickstart") == 0) {
            view_text("/docs/QUICKSTART.TXT");
            continue;
        }
        if (strcmp(line, "5") == 0 || strcmp(line, "install") == 0 || strcmp(line, "guide") == 0) {
            view_text("/docs/INSTALL.TXT");
            continue;
        }
        if (strcmp(line, "6") == 0 || strcmp(line, "about") == 0) {
            console_clear();
            command_about();
            wait_for_enter(NULL);
            continue;
        }
        wait_for_enter("Unknown launcher option.");
    }
}

static void command_open(const char *path) {
    char absolute[FS_PATH_MAX];
    arm_fs_entry_t *entry;
    resolve_path(path, absolute);
    if (strcmp(absolute, "/") == 0) {
        command_ls("/");
        return;
    }
    entry = fs_find(absolute);
    if (entry == NULL) {
        console_writeline("Path not found.");
        return;
    }
    if (entry->type == ARM_FS_DIR) {
        command_ls(absolute);
        return;
    }
    view_text(absolute);
}

static void command_find(const char *needle) {
    size_t matches = 0;
    for (size_t i = 0; i < g_fs_count; ++i) {
        if (!text_contains(g_fs[i].path, needle) && !text_contains(path_basename(g_fs[i].path), needle)) {
            continue;
        }
        shell_print_entry(&g_fs[i]);
        matches++;
    }
    if (matches == 0) {
        console_writeline("No matching files or directories.");
    }
}

static void command_write(const char *path, const char *text) {
    char absolute[FS_PATH_MAX];
    resolve_path(path, absolute);
    if (!fs_write(absolute, (const uint8_t *)text, strlen(text), ARM_FS_TEXT)) {
        console_writeline("Write failed.");
    }
}

static void command_append(const char *path, const char *text) {
    char absolute[FS_PATH_MAX];
    resolve_path(path, absolute);
    if (!fs_append_line(absolute, text)) {
        console_writeline("Append failed.");
    }
}

static void command_new(const char *path) {
    char absolute[FS_PATH_MAX];
    resolve_path(path, absolute);
    if (!fs_write(absolute, (const uint8_t *)"", 0, ARM_FS_TEXT)) {
        console_writeline("File creation failed.");
        return;
    }
    app_edit(absolute);
}

static void show_boot_dashboard(void) {
    console_set_color(EFI_LIGHTCYAN, EFI_BLACK);
    console_writeline("SNSX ARM64 for VirtualBox");
    console_set_color(EFI_WHITE, EFI_BLACK);
    console_writeline("Boot path: UEFI AArch64");
    console_writeline("Target host: Apple Silicon VirtualBox");
    console_writeline("");
    console_writeline("Included UI: launcher, file manager, calculator, text editor");
    console_writeline("Bundled docs: /docs/QUICKSTART.TXT and /docs/INSTALL.TXT");
    console_writeline("");
}

static void command_help(void) {
    console_writeline("help             Show SNSX commands");
    console_writeline("apps             Show built-in apps");
    console_writeline("clear            Clear the screen");
    console_writeline("pwd              Show current directory");
    console_writeline("ls [PATH]        List files or directories");
    console_writeline("tree [PATH]      Show a simple directory tree");
    console_writeline("cd DIR           Change directory");
    console_writeline("open PATH        Open a file or inspect a directory");
    console_writeline("find NAME        Search files and directories by name");
    console_writeline("cat FILE         Show a text file");
    console_writeline("stat PATH        Show file metadata");
    console_writeline("touch FILE       Create an empty file");
    console_writeline("new FILE         Create a file and open the editor");
    console_writeline("write FILE TEXT  Overwrite a text file from the shell");
    console_writeline("append FILE TXT  Append a line of text to a file");
    console_writeline("mkdir DIR        Create a directory");
    console_writeline("rm PATH          Remove a file or empty directory");
    console_writeline("cp SRC DST       Copy a file");
    console_writeline("mv SRC DST       Move or rename a file or directory");
    console_writeline("launcher         Open the SNSX launcher UI");
    console_writeline("files            Launch the file manager");
    console_writeline("calc [EXPR]      Calculator app");
    console_writeline("edit FILE        Text editor app");
    console_writeline("guide            View the VirtualBox install guide");
    console_writeline("about            Show system information");
    console_writeline("reboot           Reboot by returning to firmware");
}

static void command_apps(void) {
    console_writeline("SNSX built-in apps:");
    console_writeline("launcher");
    console_writeline("files");
    console_writeline("calc");
    console_writeline("edit /home/NOTES.TXT");
    console_writeline("guide");
}

static void command_ls(const char *path) {
    char absolute[FS_PATH_MAX];
    arm_fs_entry_t *entry;
    arm_fs_entry_t *entries[FILE_MANAGER_VIEW_MAX];
    resolve_path(path, absolute);
    entry = fs_find(absolute);
    if (entry != NULL && entry->type != ARM_FS_DIR) {
        shell_print_entry(entry);
        return;
    }
    if (entry == NULL && strcmp(absolute, "/") != 0) {
        console_writeline("Path not found.");
        return;
    }
    size_t count = fs_list(absolute, entries, ARRAY_SIZE(entries));
    if (count == 0) {
        console_writeline("<empty>");
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        shell_print_entry(entries[i]);
    }
}

static void tree_walk(const char *path, int depth) {
    arm_fs_entry_t *entries[FILE_MANAGER_VIEW_MAX];
    size_t count = fs_list(path, entries, ARRAY_SIZE(entries));
    for (size_t i = 0; i < count; ++i) {
        for (int indent = 0; indent < depth; ++indent) {
            console_write("  ");
        }
        shell_print_entry(entries[i]);
        if (entries[i]->type == ARM_FS_DIR) {
            tree_walk(entries[i]->path, depth + 1);
        }
    }
}

static void command_tree(const char *path) {
    char absolute[FS_PATH_MAX];
    arm_fs_entry_t *entry;
    resolve_path(path, absolute);
    entry = fs_find(absolute);
    if (entry == NULL && strcmp(absolute, "/") != 0) {
        console_writeline("Path not found.");
        return;
    }
    console_writeline(absolute);
    tree_walk(absolute, 1);
}

static void command_cat(const char *path) {
    char absolute[FS_PATH_MAX];
    arm_fs_entry_t *entry;
    resolve_path(path, absolute);
    entry = fs_find(absolute);
    if (entry == NULL) {
        console_writeline("File not found.");
        return;
    }
    if (entry->type != ARM_FS_TEXT) {
        console_writeline("That path is not a text file.");
        return;
    }
    for (size_t i = 0; i < entry->size; ++i) {
        console_putchar((char)entry->data[i]);
    }
    if (entry->size == 0 || entry->data[entry->size - 1] != '\n') {
        console_putchar('\n');
    }
}

static void command_stat(const char *path) {
    char absolute[FS_PATH_MAX];
    arm_fs_entry_t *entry;
    resolve_path(path, absolute);
    entry = fs_find(absolute);
    if (entry == NULL) {
        console_writeline("Path not found.");
        return;
    }
    console_write("Path: ");
    console_writeline(entry->path);
    console_write("Type: ");
    console_writeline(entry->type == ARM_FS_DIR ? "directory" : "text");
    console_write("Size: ");
    console_write_dec((uint32_t)entry->size);
    console_writeline(" bytes");
    if (entry->type == ARM_FS_DIR) {
        console_write("Children: ");
        console_write_dec((uint32_t)fs_count_children(entry->path));
        console_writeline("");
    }
}

static void command_about(void) {
    console_writeline("SNSX ARM64 VirtualBox Edition");
    console_writeline("UEFI-booted standalone operating environment for Apple Silicon VirtualBox.");
    console_writeline("Features: launcher UI, shell, writable RAM filesystem, file manager, calculator, text editor.");
    console_writeline("Host workflow: build SNSX-VBox-ARM64.iso, create an ARM64 EFI VM, attach the ISO, and boot.");
}

static void shell_prompt(void) {
    console_set_color(EFI_LIGHTGREEN, EFI_BLACK);
    console_write("SNSX");
    console_set_color(EFI_WHITE, EFI_BLACK);
    console_write(":");
    console_set_color(EFI_LIGHTCYAN, EFI_BLACK);
    console_write(g_cwd);
    console_set_color(EFI_WHITE, EFI_BLACK);
    console_write("> ");
}

static EFI_STATUS shell_run(void) {
    char line[SHELL_INPUT_MAX];
    char *argv[SHELL_ARG_MAX];

    console_set_color(EFI_LIGHTCYAN, EFI_BLACK);
    console_writeline("SNSX ARM64 shell ready.");
    console_set_color(EFI_WHITE, EFI_BLACK);
    console_writeline("Apps: launcher, files, calc, edit FILE, guide. Type help for commands.");

    while (1) {
        shell_prompt();
        line_read(line, sizeof(line));
        size_t argc = shell_tokenize(line, argv, ARRAY_SIZE(argv));
        if (argc == 0) {
            continue;
        }
        if (strcmp(argv[0], "help") == 0) {
            command_help();
        } else if (strcmp(argv[0], "apps") == 0) {
            command_apps();
        } else if (strcmp(argv[0], "clear") == 0) {
            console_clear();
        } else if (strcmp(argv[0], "pwd") == 0) {
            console_writeline(g_cwd);
        } else if (strcmp(argv[0], "ls") == 0) {
            command_ls(argc > 1 ? argv[1] : g_cwd);
        } else if (strcmp(argv[0], "tree") == 0) {
            command_tree(argc > 1 ? argv[1] : g_cwd);
        } else if (strcmp(argv[0], "open") == 0) {
            if (argc < 2) {
                console_writeline("Usage: open PATH");
            } else {
                command_open(argv[1]);
            }
        } else if (strcmp(argv[0], "find") == 0) {
            char query[SHELL_INPUT_MAX];
            if (argc < 2) {
                console_writeline("Usage: find NAME");
            } else {
                shell_join_args(1, argc, argv, query, sizeof(query));
                command_find(query);
            }
        } else if (strcmp(argv[0], "cd") == 0) {
            char absolute[FS_PATH_MAX];
            if (argc < 2) {
                console_writeline("Usage: cd DIR");
            } else {
                resolve_path(argv[1], absolute);
                arm_fs_entry_t *entry = fs_find(absolute);
                if ((strcmp(absolute, "/") == 0) || (entry != NULL && entry->type == ARM_FS_DIR)) {
                    strcopy_limit(g_cwd, absolute, sizeof(g_cwd));
                } else {
                    console_writeline("Directory not found.");
                }
            }
        } else if (strcmp(argv[0], "cat") == 0) {
            if (argc < 2) {
                console_writeline("Usage: cat FILE");
            } else {
                command_cat(argv[1]);
            }
        } else if (strcmp(argv[0], "stat") == 0) {
            if (argc < 2) {
                console_writeline("Usage: stat PATH");
            } else {
                command_stat(argv[1]);
            }
        } else if (strcmp(argv[0], "touch") == 0) {
            char absolute[FS_PATH_MAX];
            if (argc < 2) {
                console_writeline("Usage: touch FILE");
            } else {
                resolve_path(argv[1], absolute);
                if (!fs_write(absolute, (const uint8_t *)"", 0, ARM_FS_TEXT)) {
                    console_writeline("File creation failed.");
                }
            }
        } else if (strcmp(argv[0], "new") == 0) {
            if (argc < 2) {
                console_writeline("Usage: new FILE");
            } else {
                command_new(argv[1]);
            }
        } else if (strcmp(argv[0], "write") == 0) {
            char text[SHELL_INPUT_MAX];
            if (argc < 3) {
                console_writeline("Usage: write FILE TEXT");
            } else {
                shell_join_args(2, argc, argv, text, sizeof(text));
                command_write(argv[1], text);
            }
        } else if (strcmp(argv[0], "append") == 0) {
            char text[SHELL_INPUT_MAX];
            if (argc < 3) {
                console_writeline("Usage: append FILE TEXT");
            } else {
                shell_join_args(2, argc, argv, text, sizeof(text));
                command_append(argv[1], text);
            }
        } else if (strcmp(argv[0], "mkdir") == 0) {
            char absolute[FS_PATH_MAX];
            if (argc < 2) {
                console_writeline("Usage: mkdir DIR");
            } else {
                resolve_path(argv[1], absolute);
                if (!fs_mkdir(absolute)) {
                    console_writeline("Directory creation failed.");
                }
            }
        } else if (strcmp(argv[0], "rm") == 0) {
            char absolute[FS_PATH_MAX];
            if (argc < 2) {
                console_writeline("Usage: rm PATH");
            } else {
                resolve_path(argv[1], absolute);
                if (!fs_remove(absolute)) {
                    console_writeline("Remove failed.");
                }
            }
        } else if (strcmp(argv[0], "cp") == 0) {
            char src[FS_PATH_MAX];
            char dst[FS_PATH_MAX];
            if (argc < 3) {
                console_writeline("Usage: cp SRC DST");
            } else {
                resolve_path(argv[1], src);
                resolve_path(argv[2], dst);
                if (!fs_copy(src, dst)) {
                    console_writeline("Copy failed.");
                }
            }
        } else if (strcmp(argv[0], "mv") == 0) {
            char src[FS_PATH_MAX];
            char dst[FS_PATH_MAX];
            if (argc < 3) {
                console_writeline("Usage: mv SRC DST");
            } else {
                resolve_path(argv[1], src);
                resolve_path(argv[2], dst);
                if (!fs_move(src, dst)) {
                    console_writeline("Move failed.");
                }
            }
        } else if (strcmp(argv[0], "launcher") == 0 || strcmp(argv[0], "menu") == 0) {
            app_launcher();
            console_clear();
        } else if (strcmp(argv[0], "files") == 0) {
            app_files();
            console_clear();
        } else if (strcmp(argv[0], "calc") == 0) {
            app_calc(argc, argv);
        } else if (strcmp(argv[0], "edit") == 0) {
            char absolute[FS_PATH_MAX];
            if (argc < 2) {
                console_writeline("Usage: edit FILE");
            } else {
                resolve_path(argv[1], absolute);
                app_edit(absolute);
            }
        } else if (strcmp(argv[0], "guide") == 0) {
            view_text("/docs/INSTALL.TXT");
        } else if (strcmp(argv[0], "about") == 0) {
            command_about();
        } else if (strcmp(argv[0], "reboot") == 0) {
            console_writeline("Exit SNSX and use the VirtualBox reset button to reboot.");
            return EFI_SUCCESS;
        } else {
            console_writeline("Unknown command. Type help.");
        }
    }
}

EFI_STATUS efi_main(EFI_HANDLE image_handle, EFI_SYSTEM_TABLE *system_table) {
    UNUSED(image_handle);
    g_st = system_table;
    g_st->con_out->reset(g_st->con_out, 1);
    g_st->con_in->reset(g_st->con_in, 0);
    console_set_color(EFI_WHITE, EFI_BLACK);
    console_clear();
    fs_seed();
    show_boot_dashboard();
    app_launcher();
    console_clear();
    shell_run();
    return EFI_SUCCESS;
}
