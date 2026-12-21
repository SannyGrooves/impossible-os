/* Marks executables built through impossible_add_test_program so shipping
   checks, app builds, and packaging refuse them. */
__attribute__((section(".imtest"), used))
const char im_test_build_marker[16] = "IMPOSSIBLE_TEST";
