/* main.cpp ends in _Exit, which would skip the gcov atexit writer. */
extern void __gcov_dump(void);
extern void __real__Exit(int code) __attribute__((noreturn));
void __wrap__Exit(int code)
{
    __gcov_dump();
    __real__Exit(code);
}
