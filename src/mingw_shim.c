// 链接期垫片：满足旧版 libiup.a（gcc6/mingw 时代构建）对 __argc/__argv
// 及 iupwin_dll_hinstance 的引用。程序仍由 MinGW 的 main() 启动入口进入，
// GUI 子系统由构建参数 -mwindows 指定，这些垫片不参与运行期逻辑。
int clumsy_argc_dummy;
char **clumsy_argv_dummy;
int * const __imp___argc = &clumsy_argc_dummy;
char ** * const __imp___argv = &clumsy_argv_dummy;
