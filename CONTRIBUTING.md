# Contributing

Thanks for helping improve Vela. The project is in early development, so
please check the [README](README.md) for current capabilities and limitations
before proposing a change.

## Before opening an issue or pull request

- Use synthetic examples only. Never include real message bodies, mailbox
  addresses, credentials, access or refresh tokens, local secrets, or
  unredacted logs or screenshots.
- Keep reports focused and include steps to reproduce when relevant.
- For feature ideas, describe the problem and expected outcome rather than
  assuming a specific implementation.
- For security concerns, follow [SECURITY.md](SECURITY.md), not a public
  issue.

## Build and test

Use the prerequisites and build instructions in the [README](README.md). The
repository provides CMake presets and a CTest test target:

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

Run the relevant checks for your change and include their results in your pull
request. There is no claim of an automated CI check; checks should be run
locally unless repository automation is added in the future.

## Pull requests

- Keep changes scoped and explain the user-visible effect or motivation.
- Update documentation when behavior or setup instructions change.
- Include tests for changed behavior where appropriate.
- Clearly mark known limitations; do not describe unfinished behavior as
  implemented.
- Review the diff for private information before publishing it.

## Signed commits

The maintainer's workflow requires **every commit to be cryptographically
signed**. Configure GitHub-supported commit signing for your account and verify
that each commit in the pull request is recognized as **Verified** by GitHub.
Unsigned or unverifiable commits do not meet the contribution requirements.
