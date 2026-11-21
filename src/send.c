#include "send.h"

#include "mc/platform/platform.h"
#include "mc/text/path.h"

// Messages.app can take a while to launch before it answers.
enum { SEND_TIMEOUT_MS = 30000 };

// The scripts' last %s is what to send: the text, or the file at that path.
static const char SEND_TO_CHAT_SCRIPT[] = "on run argv\n"
                                          "    tell application \"Messages\" to send %s to chat id (item 1 of argv)\n"
                                          "end run\n";

// The handle script's first %s is the service type, iMessage or SMS.
static const char SEND_SCRIPT[] = "on run argv\n"
                                  "    tell application \"Messages\"\n"
                                  "        set targetService to 1st account whose service type = %s\n"
                                  "        send %s to participant (item 1 of argv) of targetService\n"
                                  "    end tell\n"
                                  "end run\n";

static const char *const CONTENT_SCRIPT[] = {
    [CONTENT_TEXT] = "(item 2 of argv)",
    [CONTENT_FILE] = "(POSIX file (item 2 of argv) as alias)",
};

// osascript's error for an Apple event the user has not allowed.
static const char AUTOMATION_DENIED[] = "-1743";
static const char AUTOMATION_HINT[] =
    "allow your terminal to control Messages in System Settings > Privacy & Security > Automation";

// run_applescript runs script with arguments as its argv. The "--" ends
// osascript's options, so an argument such as "-e ..." stays an argument.
[[nodiscard]] static Error run_applescript(Arena *arena, const char *script, StringList arguments, String *output,
                                           Err *err)
{
    StringList argv = { 0 };
    strlist_push(arena, &argv, S("/usr/bin/osascript"));
    strlist_push(arena, &argv, S("-e"));
    strlist_push(arena, &argv, S(script));
    strlist_push(arena, &argv, S("--"));
    strlist_push_all(arena, &argv, arguments);
    ProcessResult result;
    Error error = process_run_timeout(arena, argv, (String){ 0 }, SEND_TIMEOUT_MS, &result, err);
    if (error != ERR_OK) {
        return err_wrap(err, error, "osascript");
    }
    String message = str_trim(result.stderr_text);
    if (result.exit_code != 0 && str_contains(message, S(AUTOMATION_DENIED))) {
        return err_set(err, ERR_PLATFORM, "%.*s; %s", (int)message.len, message.data, AUTOMATION_HINT);
    }
    if (result.exit_code != 0) {
        return err_set(err, ERR_PLATFORM, "osascript: %.*s", (int)message.len, message.data);
    }
    *output = str_trim(result.stdout_text);
    return ERR_OK;
}

bool recipient_is_handle(String to)
{
    if (str_contains(to, S("@"))) {
        return true;
    }
    for (size_t i = 0; i < to.len; i++) {
        if (!strchr("+0123456789 -()", to.data[i])) {
            return false;
        }
    }
    return true;
}

enum { STAGED_NAME_BYTES = 8 };

// stage_attachment copies the file at path into a fresh directory under root,
// keeping its name, and gives the copy's path. Messages sends a file it cannot
// read, such as one on the Desktop, as a generic file without its contents,
// so it gets a copy under its own Attachments directory, as imsg does. The copy
// stays: Messages uploads it after send returns.
[[nodiscard]] static Error stage_attachment(Arena *arena, String path, String root, String *staged, Err *err)
{
    unsigned char name[STAGED_NAME_BYTES];
    String contents;
    Error error = random_bytes(name, sizeof name, err);
    if (error == ERR_OK) {
        error = file_read_all(arena, path, &contents, err);
    }
    if (error != ERR_OK) {
        return error;
    }
    StringBuilder dir = str_builder_create(arena, 2 * sizeof name);
    for (size_t i = 0; i < sizeof name; i++) {
        str_builder_append_format(&dir, "%02x", name[i]);
    }
    String directory = path_join(arena, path_absolute(arena, root), str_builder_finish(&dir));
    error = dir_create_all(directory, 0700, err);
    if (error != ERR_OK) {
        return error;
    }
    *staged = path_join(arena, directory, path_base(path));
    return file_write_all(*staged, contents, 0600, err);
}

static String attachments_root(Arena *arena)
{
    return path_join(arena, env_home(arena), S("Library/Messages/Attachments/imcg"));
}

// prepare_content checks content and gives it as the script's second argument:
// a text as written, a file as the path of its staged copy.
[[nodiscard]] static Error prepare_content(Arena *arena, Content kind, String content, String *argument, Err *err)
{
    if (content.len == 0) {
        return err_set(err, ERR_INVALID_ARGUMENT, kind == CONTENT_FILE ? "a file is needed" : "a text is needed");
    }
    *argument = content;
    if (kind == CONTENT_TEXT) {
        return ERR_OK;
    }
    FileInfo info;
    Error error = file_info_follow(content, &info, err);
    if (error != ERR_OK) {
        return error;
    }
    if (!info.exists || info.is_dir) {
        return err_set(err, ERR_NOT_FOUND, "no file '%.*s'", (int)content.len, content.data);
    }
    return stage_attachment(arena, content, attachments_root(arena), argument, err);
}

// send_content runs script, which sends its second argument to its first.
[[nodiscard]] static Error send_content(Arena *arena, String script, String target, Content kind, String content,
                                        Err *err)
{
    String argument;
    Error error = prepare_content(arena, kind, content, &argument, err);
    if (error != ERR_OK) {
        return error;
    }
    StringList arguments = { 0 };
    strlist_push(arena, &arguments, target);
    strlist_push(arena, &arguments, argument);
    String output;
    return run_applescript(arena, script.data, arguments, &output, err);
}

static String send_script(Arena *arena, Service service, Content kind)
{
    return str_format(arena, SEND_SCRIPT, service == SERVICE_SMS ? "SMS" : "iMessage", CONTENT_SCRIPT[kind]);
}

Error message_send(Arena *arena, String to, Service service, Content kind, String content, Err *err)
{
    if (to.len == 0) {
        return err_set(err, ERR_INVALID_ARGUMENT, "a recipient is needed");
    }
    return send_content(arena, send_script(arena, service, kind), to, kind, content, err);
}

Error message_send_to_chat(Arena *arena, String chat_guid, Content kind, String content, Err *err)
{
    return send_content(arena, str_format(arena, SEND_TO_CHAT_SCRIPT, CONTENT_SCRIPT[kind]), chat_guid, kind, content,
                        err);
}
