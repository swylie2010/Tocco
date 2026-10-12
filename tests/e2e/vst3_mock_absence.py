"""R29 §3 -- the check that keeps the mock plugins out of the shipped app.

WHY THIS FILE EXISTS. Tocco builds twice: `Tocco.exe`, which ships, and
`Tocco_testing.exe`, which links four fake plugins the test suite needs. The
property being defended is that the first one contains none of the second one's
scaffolding. That check lived inside `test_vst3_e2e.py`, which died on an
`AttributeError` before reaching it, so nothing had asked the question since
2026-08-16 -- and the loop that asked it iterated a possibly-empty list and
asserted nothing when it was empty, which is a green light wired to nothing.

TWO INSTRUMENTS, DIFFERENT SHAPES, so a fault in one cannot make the other lie:

  1. THE BINARY. Read both executables and look for the mock plugin names. This
     needs no scan, no launch and no plugin installed anywhere, so it is always
     available -- and it carries a CONTROL: `Tocco_testing.exe` must CONTAIN the
     names. A search that finds nothing in both files has proved nothing about
     either, and says so instead of passing.

  2. THE SHADOW STATE. Ask the running shipped app what plugins it knows about
     and require every entry to be an object with a name and a path. An empty
     list is not evidence of absence and is never reported as if it were; it is
     accepted only when the app also says its scan finished, and even then the
     conclusion is credited to instrument 1, out loud.
"""

import os

# The plugin NAMES only. Deliberately not "_mock_identifier": the shipped build
# legitimately contains that literal, because the engine scrubs stale mock
# entries out of a user's saved plugin scan and needs the string to recognise
# them. Its presence is the cleanup working. Same list as the CI step in
# .github/workflows/ci.yml.
MOCK_PLUGIN_NAMES = ("Mock Synth", "Mock Bomb", "Mock Crash", "Mock MultiBus")


def _markers_in(path):
    """Which mock plugin names appear in the bytes of one executable."""
    with open(path, "rb") as handle:
        text = handle.read().decode("latin-1")
    return [name for name in MOCK_PLUGIN_NAMES if name in text]


def verify_binaries(shipped_exe, testing_exe):
    """Instrument 1. Raises if the shipped binary carries scaffolding, or if the
    control shows the search itself is not working."""
    if not os.path.exists(shipped_exe):
        raise AssertionError(
            "Mock-absence binary check has no shipped executable to read: "
            + shipped_exe
            + ". This check cannot be skipped quietly -- build Tocco first."
        )

    if os.path.exists(testing_exe):
        control = _markers_in(testing_exe)
        if not control:
            raise AssertionError(
                "CONTROL FAILED: none of "
                + str(list(MOCK_PLUGIN_NAMES))
                + " was found in "
                + testing_exe
                + ", the binary that is supposed to contain them. The search is "
                "broken, so its silence about "
                + shipped_exe
                + " means nothing. Fix the search before trusting either result."
            )
        print("[mock-absence] control: " + testing_exe + " contains " + str(control))
    else:
        raise AssertionError(
            "CONTROL MISSING: " + testing_exe + " is not built, so there is no way "
            "to show that the mock-name search can find anything at all. Build "
            "the testing executable, or this check is a light with no bulb."
        )

    found = _markers_in(shipped_exe)
    if found:
        raise AssertionError(
            "Shipped executable " + shipped_exe + " contains test scaffolding: " + str(found)
        )
    print("[mock-absence] " + shipped_exe + " contains none of " + str(list(MOCK_PLUGIN_NAMES)))


def verify_shadow_plugin_list(meta, forbid_mocks=True):
    """Instrument 2. Check the shape of `scanned_plugins` and, when the caller is
    looking at the SHIPPED app, that none of it is a mock.

    `meta` is the `project_metadata` object out of get_shadow_state. Returns the
    number of entries actually examined, so the caller can say how much evidence
    this door produced rather than implying it produced some.

    `forbid_mocks` is False when the app under test is `Tocco_testing.exe`, which
    is BUILT to contain the mock plugins -- refusing them there would be refusing
    the control. The SHAPE half runs either way, and the shape half is the one
    that would have caught the 2026-08-29 nesting."""
    if not isinstance(meta, dict):
        raise AssertionError(
            "get_shadow_state returned no project_metadata object (got "
            + type(meta).__name__
            + "). The mock-plugin check cannot read a list that is not there."
        )
    if "scanned_plugins" not in meta:
        raise AssertionError(
            "get_shadow_state has no 'scanned_plugins' field. An absent field is "
            "not an empty list and is not evidence that no mock plugin is loaded."
        )

    plugins = meta["scanned_plugins"]
    if not isinstance(plugins, list):
        raise AssertionError(
            "'scanned_plugins' is a " + type(plugins).__name__ + ", not a list."
        )

    for index, entry in enumerate(plugins):
        # This is the assertion that was missing. On 2026-08-29 the MCP server
        # started handing a juce::var to a parameter typed juce::Array<juce::var>,
        # whose single-element constructor is not explicit, so every plugin
        # object arrived wrapped in a one-element list -- and the old loop met
        # that with `AttributeError` rather than a sentence anybody could act on.
        if not isinstance(entry, dict):
            raise AssertionError(
                "scanned_plugins["
                + str(index)
                + "] is a "
                + type(entry).__name__
                + ", not an object. The contract in src/shadow/ShadowState.h is a "
                "list of objects carrying name/path/format; a list of lists means "
                "the array was wrapped one level too deep on its way out."
            )
        for field in ("name", "path"):
            if field not in entry:
                raise AssertionError(
                    "scanned_plugins[" + str(index) + "] has no '" + field + "' field: "
                    + str(sorted(entry.keys()))
                )

        if not forbid_mocks:
            continue

        name = entry["name"]
        path = entry["path"]
        if isinstance(name, str) and name.startswith("Mock "):
            raise AssertionError("Found mock plugin name '" + name + "' in the shipped executable!")
        if isinstance(path, str) and "_mock_identifier" in path:
            raise AssertionError("Found mock plugin path '" + path + "' in the shipped executable!")

    return len(plugins)


def report_shadow_evidence(examined, scan_status, shipped_exe):
    """Say what the shadow door actually proved. It is allowed to prove nothing;
    it is not allowed to look as though it proved something."""
    if examined > 0:
        print(
            "[mock-absence] shadow state: examined "
            + str(examined)
            + " scanned plugin(s) in "
            + shipped_exe
            + ", none of them a mock."
        )
        return

    if scan_status not in ("complete", "completed", "idle", "done"):
        raise AssertionError(
            "scanned_plugins is empty and plugin_scan_status is '"
            + str(scan_status)
            + "', so the list is empty because nothing has finished looking. That "
            "is not evidence of absence. Wait for the scan, or read the result "
            "from the binary check instead."
        )

    print(
        "[mock-absence] shadow state: NO EVIDENCE FROM THIS DOOR -- the scan "
        "finished and this machine has no plugins installed, so the empty list "
        "says nothing about mocks. The absence claim rests entirely on the "
        "binary check above."
    )


def _refuses(callable_, expected_fragment, description):
    """Run something that must raise, and check WHY it raised, not just that it did.

    Rule 27: a check this project has only ever seen say yes is not evidence, and
    a refusal for the wrong reason will wave the next forgery through."""
    try:
        callable_()
    except AssertionError as failure:
        if expected_fragment not in str(failure):
            raise AssertionError(
                "Forgery '" + description + "' was refused for the WRONG reason.\n"
                "  expected the message to mention: " + expected_fragment + "\n"
                "  actual message: " + str(failure)
            )
        print("[mock-absence] forgery refused as designed: " + description)
        return
    raise AssertionError(
        "Forgery '" + description + "' was ACCEPTED. The mock-plugin guard cannot "
        "fail, so its agreement means nothing."
    )


def selftest():
    """Show the guard saying no, five times, before it is allowed to say yes."""
    _refuses(lambda: verify_shadow_plugin_list(None),
             "no project_metadata object",
             "no project_metadata at all")

    _refuses(lambda: verify_shadow_plugin_list({}),
             "not an empty list",
             "the scanned_plugins field is missing")

    _refuses(lambda: verify_shadow_plugin_list({"scanned_plugins": {"name": "x"}}),
             "not a list",
             "scanned_plugins is an object")

    # The exact shape the MCP server produced from 2026-08-29: the whole array
    # wrapped in a one-element array.
    _refuses(lambda: verify_shadow_plugin_list(
                 {"scanned_plugins": [[{"name": "Dexed", "path": "d.vst3"}]]}),
             "wrapped one level too deep",
             "the F37 nesting: a list of lists")

    _refuses(lambda: verify_shadow_plugin_list(
                 {"scanned_plugins": [{"name": "Mock Synth", "path": "m.vst3"}]}),
             "Found mock plugin name",
             "a mock plugin present in the shipped app")

    _refuses(lambda: verify_shadow_plugin_list(
                 {"scanned_plugins": [{"name": "Dexed", "path": "x_mock_identifier"}]}),
             "Found mock plugin path",
             "a mock plugin path in the shipped app")

    _refuses(lambda: report_shadow_evidence(0, "scanning", "Tocco.exe"),
             "not evidence of absence",
             "an empty list read while the scan is still running")

    # forbid_mocks=False is for the testing binary, which is SUPPOSED to carry
    # mocks. It must not become a way to skip the shape check as well -- that
    # check is the one that would have caught the 2026-08-29 nesting.
    _refuses(lambda: verify_shadow_plugin_list(
                 {"scanned_plugins": [[{"name": "Mock Synth", "path": "m.vst3"}]]},
                 forbid_mocks=False),
             "wrapped one level too deep",
             "the F37 nesting, with mock names allowed")

    # And it must accept a well-formed, mock-free list -- a gate that only ever
    # says no is as useless as one that only ever says yes.
    accepted = verify_shadow_plugin_list(
        {"scanned_plugins": [{"name": "Dexed", "path": "dexed.vst3", "format": "VST3"}]})
    if accepted != 1:
        raise AssertionError("Expected the guard to examine 1 plugin, it reported " + str(accepted))
    print("[mock-absence] accepted: 1 well-formed entry, name 'Dexed', path 'dexed.vst3'.")
