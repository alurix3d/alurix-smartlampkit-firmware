# Contributing

Thank you for contributing to the Alurix Smart Lamp Kit firmware. Please read this guide before opening an issue or pull request, because this repository follows a snapshot workflow.

## How this repository works

This repository is a **one-way snapshot** of the firmware tree from a private development repository. Active development takes place there, and each release publishes a new snapshot commit here. Pull requests are never merged directly on GitHub.

- **Issues are welcome.** Use the provided issue templates so we have the firmware name, version, and details needed to investigate. To report a security vulnerability, follow [SECURITY.md](SECURITY.md) instead of opening a public issue.
- **Pull requests are welcome.** For large changes, open an issue first so we can agree on the approach. When a pull request is accepted, we import your commits into the private repository by **cherry-pick** (preserving your Git authorship), close the pull request with a note, and publish the change in a later snapshot.
- **Hardware testing happens after import.** On-device hardware tests run in our internal test environment rather than in this repository, so a change that builds and passes host tests here may still need follow-up adjustments after hardware testing.

## Sign off your commits (DCO)

Every commit must include a `Signed-off-by` trailer certifying that you wrote the work or have the right to submit it under the [Developer Certificate of Origin 1.1](https://developercertificate.org/):

```sh
git commit -s
```

Use the name and email address you want recorded in the public Git history. We cannot import commits without a DCO sign-off.

## License and trademarks

All firmware in this repository is licensed under **GPL-3.0-only**. By submitting a contribution, you agree that your work is licensed under GPL-3.0-only as well.

"Alurix" and the Alurix logo are **not** licensed under the GPL. See [README.md](README.md) for details.

## Before you open a pull request

Build every firmware affected by your change using the tool versions listed in [README.md](README.md), and run the host test suite:

```sh
cd firmware/tests/host
make test
```

Check these project rules before submitting:

- **Tests:** Include a host test for any bug fix or change to `firmware/shared/`. A bug-fix test should fail without your fix and pass with it.
- **Shared contracts:** Always use the constants in `firmware/shared/include/lamp_nvs.h` for NVS namespaces and keys and `firmware/shared/include/lamp_gpio.h` for GPIO pins—never hardcode literal strings or pin numbers.
- **NVS compatibility:** Never change the type or meaning of an existing NVS key. To store new data, add a new key, increment `NVS_SCHEMA_VERSION` in `firmware/shared/include/lamp_nvs.h`, and add an additive migration step in `firmware/shared/src/lamp_nvs_migrate.c`.
- **Event log privacy:** Never write Wi-Fi network names (SSIDs), passwords, user-assigned device names, or IP addresses to the persistent event log.
- **Flash budget:** Review the post-build binary size report. `setup-portal` is the tightest image, and its partition size does not grow.

Source comments occasionally reference internal `BUG-NNN` tracking numbers or `docs/` paths from the private development repository. You do not need those references to build, test, or modify the firmware.
