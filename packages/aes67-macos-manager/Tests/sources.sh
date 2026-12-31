# shellcheck shell=bash
# sources.sh
# What the host tests are compiled from, relative to the package. One list for
# run-tests.sh and for the sanitizer and coverage builds of scripts/gate.sh,
# which source it: a file that one of them does not know breaks that build only,
# and nobody sees it until somebody asks for the analysis.

# shellcheck disable=SC2034  # used by who sources it
HOST_TEST_SOURCES=(
    Models/PrivilegedScript.swift
    Models/NmosResources.swift
    Models/SessionList.swift
    Models/DriverVersion.swift
    Models/DriverInstaller.swift
    Tests/DriverInstallerTests.swift
    Models/SDPLines.swift
    Models/SDPClock.swift
    Models/SDPImport.swift
    Models/StreamInfo.swift
    Uninstaller/UninstallPlan.swift
    Tests/PrivilegedScriptTests.swift
    Tests/NmosResourcesTests.swift
    Tests/SessionListTests.swift
    Tests/DriverVersionTests.swift
    Tests/SDPClockTests.swift
    Tests/SDPLinesTests.swift
    Tests/SDPImportTests.swift
    Tests/StreamInfoTests.swift
    Tests/main.swift
)
