// 链接期垫片：满足旧版 libiup.a（gcc6/mingw 时代构建）中 WinMain 垫片对象
// 对 __imp___argc / __imp___argv 的 dllimport 引用。
// 本工程用 Console 子系统直接从 main() 入口启动，库内 WinMain 不会被调用，
// 这两个符号只需在链接期可解析，运行期取值无意义。
// （该对象同时定义了 IUP Windows 驱动引用的 iupwin_dll_hinstance，无法绕开链接。）
int clumsy_argc_dummy;
char **clumsy_argv_dummy;
int * const __imp___argc = &clumsy_argc_dummy;
char ** * const __imp___argv = &clumsy_argv_dummy;
