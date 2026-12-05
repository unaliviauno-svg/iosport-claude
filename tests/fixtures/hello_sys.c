// Links against our own libSystem stub: exercises LC_LOAD_DYLIB, binds, and rebases.
extern int puts(const char *);
static const char *const messages[] = {"first", "second", "third"};
typedef int (*fn_t)(const char *);
static fn_t const table[] = {puts};
int main(void) {
    for (int i = 0; i < 3; i++) table[0](messages[i]);
    return 7;
}
