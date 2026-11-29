// Android launcher, background-save, force-stop and relaunch checks are run by
// .github/scripts/android-emulator-recovery.sh after instrumentation exits.
// Keeping UI lifecycle automation outside the attached runner prevents emulator
// System UI stalls from being mistaken for an application assertion failure and
// avoids force-stopping the process while its test controller is still attached.
