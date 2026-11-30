## Summary

<!-- Concise summary of the problem solved and changes made. -->

## Verification

- [ ] Headless `ctest` passes (`cmake -S . -B build && cmake --build build && ctest --test-dir build --output-on-failure`)
- [ ] GUI / `clang-tidy` checks pass (if GUI/C++ files were touched)
- [ ] `python3 scripts/generate_schema.py --check`
- [ ] `python3 scripts/build_architecture_docs.py --check`
- [ ] `python3 tests/clean_branding_test.py`

## Related Issues / Docs

<!-- Link any related issues or updated architecture/validation notes. -->
