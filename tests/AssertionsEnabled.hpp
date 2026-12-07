// Test-only prelude: retain checks without conflicting MSVC /D and /U flags.
#ifdef NDEBUG
#undef NDEBUG
#endif
