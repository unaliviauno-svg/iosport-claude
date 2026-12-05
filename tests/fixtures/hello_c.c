// Freestanding fixture: no headers, one imported symbol, returns 42.
extern int puts(const char *);
int main(void) {
    puts("hello from fixture");
    return 42;
}
