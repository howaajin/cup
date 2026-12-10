#include "core/allocator.h"
#include "core/os.h"
#include "core/platform.h"
#include "core/string.h"
#include "cup/c_toolchain/c_toolchain.h"
#include "cup/c_toolchain/ext_node_type.h"
#include "cup/c_toolchain/link_cmd.h"
#include "cup/entry.h"
#include "cup/var.h"

char const* zed_debugger_adapter = NULL;
bool b_generate_zed_files = false;
extern ToolchainType default_toolchain;
extern Node** nodes;
extern bool b_test_enabled;

typedef struct ZedDebugEntry
{
    char const* label;
    char const* adapter;
    char const* program;
    char const* build_target;
    char const** args;
    size_t num_args;
} ZedDebugEntry;

static char const* get_zed_self_command_prefix(void)
{
    if (CURRENT_PLATFORM == PLATFORM_WINDOWS)
    {
        return ".\\\\";
    }
    return "./";
}

static char* print_zed_debug_entry(char* str, ZedDebugEntry const* entry, Allocator* allocator)
{
    string_printf(allocator, str, "    {\n");
    string_printf(allocator, str, "        \"label\": \"%s\",\n", entry->label);
    string_printf(allocator, str, "        \"adapter\": \"%s\",\n", entry->adapter);
    string_printf(allocator, str, "        \"request\": \"launch\",\n");
    string_printf(allocator, str, "        \"program\": \"$ZED_WORKTREE_ROOT/%s\",\n", entry->program);
    string_printf(allocator, str, "        \"cwd\": \"$ZED_WORKTREE_ROOT\"");
    if (entry->args && entry->num_args > 0)
    {
        string_printf(allocator, str, ",\n");
        string_printf(allocator, str, "        \"args\": [");
        for (size_t i = 0; i != entry->num_args; i++)
        {
            if (i != 0)
            {
                string_printf(allocator, str, ", ");
            }
            string_printf(allocator, str, "\"%s\"", entry->args[i]);
        }
        string_printf(allocator, str, "]");
    }
    if (entry->build_target)
    {
        char const* self_name = get_var("self_name");
        char const* cmd_prefix = get_zed_self_command_prefix();
        string_printf(allocator, str, ",\n");
        string_printf(allocator, str, "        \"build\": {\n");
        string_printf(allocator, str, "            \"command\": \"%s%s%s\",\n", cmd_prefix, self_name, EXE_EXT);
        string_printf(allocator, str, "            \"args\": [\"%s\"],\n", entry->build_target);
        string_printf(allocator, str, "            \"cwd\": \"$ZED_WORKTREE_ROOT\"\n");
        string_printf(allocator, str, "        }");
    }
    string_printf(allocator, str, "\n    }");
    return str;
}

static char const* get_toolchain_zed_debugger_adapter(ToolchainType toolchain)
{
    (void)toolchain;
    if (zed_debugger_adapter == NULL)
    {
        return "CodeLLDB";
    }
    return zed_debugger_adapter;
}

static char const* get_exe_zed_debugger_adapter(Node* exe)
{
    if (exe->build_cmd && exe->build_cmd->cmd_ext_type == C_CMD_LINK)
    {
        LinkCmd* link = (LinkCmd*)exe->build_cmd;
        return get_toolchain_zed_debugger_adapter(link->toolchain);
    }
    return get_toolchain_zed_debugger_adapter(default_toolchain);
}

static char* print_zed_debug_configurations(char* str, Allocator* allocator)
{
    string_printf(allocator, str, "[\n");
    bool b_first = true;
    for (size_t i = 0; i != array_size(nodes); i++)
    {
        Node* node = nodes[i];
        if (node->node_type != NODE_TYPE_FILE || node->file_type != FILE_TYPE_EXE)
        {
            continue;
        }
        ZedDebugEntry entry = {
            .program = node->path,
            .adapter = get_exe_zed_debugger_adapter(node),
            .build_target = (node->build_cmd != NULL) ? node->path : NULL,
        };
        if (is_test_exe(node))
        {
            char const** entries = get_test_entries(node);
            for (size_t j = 0; j != array_size(entries); j++)
            {
                entry.label = string_from_print(allocator_temp(), "%s %s", node->path, entries[j]);
                entry.args = &entries[j];
                entry.num_args = 1;
                if (b_first)
                {
                    b_first = false;
                }
                else
                {
                    string_printf(allocator, str, ",\n");
                }
                str = print_zed_debug_entry(str, &entry, allocator);
            }
        }
        entry.label = node->path;
        entry.args = node->debugger_run_arguments;
        entry.num_args = array_size(node->debugger_run_arguments);
        if (b_first)
        {
            b_first = false;
        }
        else
        {
            string_printf(allocator, str, ",\n");
        }
        str = print_zed_debug_entry(str, &entry, allocator);
    }
    if (!b_first)
    {
        string_printf(allocator, str, "\n");
    }
    string_printf(allocator, str, "]\n");
    return str;
}

static char* gen_zed_debug_json_string(Allocator* allocator)
{
    char* result = NULL;
    return print_zed_debug_configurations(result, allocator);
}

static bool gen_zed_debug_json_check_dirty(Node* cmd)
{
    if (cmd_check_dirty(cmd))
    {
        return true;
    }
    Allocator* temp_allocator = allocator_create_chained();
    char* new_debug_json = gen_zed_debug_json_string(allocator_c());
    char const* path = cmd->outputs[0]->path;
    char* old_content = os_read_all(temp_allocator, path);
    bool b_dirty = false;
    if (old_content == NULL || !string_equal(old_content, new_debug_json))
    {
        cmd->extra_data = new_debug_json;
        b_dirty = true;
    }
    else
    {
        array_free(allocator_c(), new_debug_json);
    }
    allocator_destroy(temp_allocator);
    return b_dirty;
}

static int gen_zed_debug_json_callback(Node* cmd)
{
    char* debug_json = cmd->extra_data;
    if (!debug_json)
    {
        debug_json = gen_zed_debug_json_string(allocator_c());
    }
    os_create_directory_tree(".zed");
    char const* path = cmd->outputs[0]->path;
    os_write_all(path, debug_json, array_size(debug_json));
    array_free(allocator_c(), debug_json);
    return EXIT_SUCCESS;
}

void set_generate_zed_files_enabled(bool enabled)
{
    b_generate_zed_files = enabled;
}

void set_zed_debugger_adapter(char const* adapter)
{
    zed_debugger_adapter = adapter;
}

ENTRY(gen_zed_debug_json)
{
    Node* output = get_or_add_file(".zed/debug.json");
    Node* cmd = CALLBACK_CMD(gen_zed_debug_json_callback, output->path);
    node_set_alias(output, "zed_debug");
    node_set_check_dirty_fn(cmd, gen_zed_debug_json_check_dirty);
    cmd_add_output(cmd, output);
    cmd_set_description(cmd, fmt("{color_exe}Generating{#} {color_out}{:n}{#}", output));

    output->b_default_excluded = !b_generate_zed_files;
    cmd->b_default_excluded = !b_generate_zed_files;
}

static char* gen_zed_tasks_json_string(Allocator* allocator)
{
    char* result = NULL;
    string_printf(allocator, result, "[\n");
    char const* self_name = get_var("self_name");
    char const* cmd_prefix = get_zed_self_command_prefix();
    bool b_first = true;
    for (uint64_t i = 0; i != array_size(nodes); i++)
    {
        Node* node = nodes[i];
        if (node->node_type != NODE_TYPE_FILE || node->build_cmd == NULL)
        {
            continue;
        }
        if (b_first)
        {
            b_first = false;
        }
        else
        {
            string_printf(allocator, result, ",\n");
        }
        string_printf(allocator, result, "    {\n");
        string_printf(allocator, result, "        \"label\": \"%s\",\n", node->path);
        string_printf(allocator, result, "        \"command\": \"%s%s%s\",\n", cmd_prefix, self_name, EXE_EXT);
        string_printf(allocator, result, "        \"args\": [\"%s\"],\n", node->path);
        string_printf(allocator, result, "        \"cwd\": \"$ZED_WORKTREE_ROOT\"\n");
        string_printf(allocator, result, "    }");
    }
    // All
    if (!b_first)
    {
        string_printf(allocator, result, ",\n");
    }
    string_printf(allocator, result, "    {\n");
    string_printf(allocator, result, "        \"label\": \"All\",\n");
    string_printf(allocator, result, "        \"command\": \"%s%s%s\",\n", cmd_prefix, self_name, EXE_EXT);
    string_printf(allocator, result, "        \"cwd\": \"$ZED_WORKTREE_ROOT\"\n");
    string_printf(allocator, result, "    },\n");
    // Clean
    string_printf(allocator, result, "    {\n");
    string_printf(allocator, result, "        \"label\": \"Clean\",\n");
    string_printf(allocator, result, "        \"command\": \"%s%s%s\",\n", cmd_prefix, self_name, EXE_EXT);
    string_printf(allocator, result, "        \"args\": [\"-clean\"],\n");
    string_printf(allocator, result, "        \"cwd\": \"$ZED_WORKTREE_ROOT\"\n");
    string_printf(allocator, result, "    }");
    // Test
    if (b_test_enabled)
    {
        string_printf(allocator, result, ",\n");
        string_printf(allocator, result, "    {\n");
        string_printf(allocator, result, "        \"label\": \"Test\",\n");
        string_printf(allocator, result, "        \"command\": \"%s%s%s\",\n", cmd_prefix, self_name, EXE_EXT);
        string_printf(allocator, result, "        \"args\": [\"-test\"],\n");
        string_printf(allocator, result, "        \"cwd\": \"$ZED_WORKTREE_ROOT\"\n");
        string_printf(allocator, result, "    }");
    }
    string_printf(allocator, result, "\n]\n");
    return result;
}

static bool gen_zed_tasks_json_check_dirty(Node* cmd)
{
    if (cmd_check_dirty(cmd))
    {
        return true;
    }
    char* new_content = gen_zed_tasks_json_string(allocator_c());
    char const* path = cmd->outputs[0]->path;
    Allocator* allocator = allocator_create_chained();
    char const* old = os_read_all(allocator, path);
    bool b_dirty = false;
    if (old == NULL || !string_equal(new_content, old))
    {
        b_dirty = true;
        cmd->extra_data = new_content;
    }
    else
    {
        array_free(allocator_c(), new_content);
    }
    allocator_destroy(allocator);
    return b_dirty;
}

static int gen_zed_tasks_json_callback(Node* cmd)
{
    char* content = cmd->extra_data;
    if (!content)
    {
        content = gen_zed_tasks_json_string(allocator_c());
    }
    os_create_directory_tree(".zed");
    char const* path = cmd->outputs[0]->path;
    os_write_all(path, content, array_size(content));
    array_free(allocator_c(), content);
    return EXIT_SUCCESS;
}

ENTRY(gen_zed_tasks_json)
{
    Node* output = get_or_add_file(".zed/tasks.json");
    output->b_default_excluded = !b_generate_zed_files;
    Node* cmd = CALLBACK_CMD(gen_zed_tasks_json_callback, NULL);
    cmd->b_default_excluded = !b_generate_zed_files;
    node_set_alias(output, "zed_tasks");
    node_set_check_dirty_fn(cmd, gen_zed_tasks_json_check_dirty);
    cmd_add_output(cmd, output);
    cmd_set_description(cmd, fmt("{color_exe}Generating{#} {color_out}{:n}{#}", output));
}