/* wemAOS P3 内部接口：app.c 调用的系统帮助函数（由 system.c 实现） */
#ifndef P3_SHELL_API_H
#define P3_SHELL_API_H

static int shell_kb_open(const char *title, u32 tlen, const char *initial, u32 ilen);
static void shell_toast_c(const char *msg, u32 len);
static int shell_fs_read_app(const char *name, u32 nlen, char **out, u32 *olen);
static int shell_fs_write_app(const char *name, u32 nlen, const char *data, u32 dlen);
static int shell_fs_delete_app(const char *name, u32 nlen);
static int shell_fs_list_app(wm_VM *vm, wm_Value *ret);
static void sys_register_module(wm_VM *vm);

#endif
