/* Shared only by the optional Wine test binaries. No fabricated device ID. */
#define PIPE_ROOT "\\\\.\\pipe\\"
#define TAG "TOBIIPRP-"
#define PRP_FILE "C:\\vpe-prp.ini"
static inline int valid_id(const char *id)
{
    return !strncmp(id,"VRU02-",6) && id[6] && strlen(id)<80 &&
        strspn(id, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-")==strlen(id);
}
