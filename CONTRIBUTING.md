# Pull Request Template

## Description

Please include a summary of the changes and the motivation behind this PR.  
Also include relevant issues or feature requests that this PR addresses.

Fixes # (issue)

---

## Type of Change

Please delete options that are not relevant:

- [ ] Bug fix (non-breaking change)
- [ ] New feature (non-breaking change)
- [ ] Breaking change (fix or feature that would cause existing functionality to change)
- [ ] Documentation update
- [ ] Tests / CI improvements

---

## How Has This Been Tested?

Please describe the tests you ran to verify your changes.  
Provide instructions so others can reproduce. Examples:

```bash
# From the root Vix workspace, using a locally built Seed
vix-seed . --target cli::cli --profile release --jobs 2

# With that checkout's newly built CLI, select the affected native test
vix test cli::native-qualification-config-contract --backend native --fail-fast
```

Use the actual freshly built executable paths, rather than an older installed
distribution. Root `CONTRIBUTING.md` describes reference Seed preparation and
the explicit local dependency prerequisites. Test names and execution policies
are declared in `modules/cli/vix.toml`.

Include details of your test coverage if applicable.

## Checklist

My code follows the style guidelines of this project

I have performed a self-review of my own code

I have commented my code, particularly in hard-to-understand areas

I have updated documentation if necessary

I have added tests that prove my fix is effective or that my feature works

All new and existing tests passed

## Additional Notes

Add any other information or context about the pull request here.
Screenshots, benchmarks, or flamegraphs are welcome if they demonstrate improvements or fixes.
