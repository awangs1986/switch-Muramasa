/* PLANB-55: build provenance shown on the earliest loading overlay.
 *
 * The two host build scripts overwrite the copy in their own output directory
 * (build-windows-x64/ or build-switch/) with the git short hash of the tree
 * they are about to compile, and that directory is first on the include path.
 * This committed copy is the fallback for a build that does not run the
 * scripts (for example a single-file compile in an editor). */
#ifndef B04_BUILD_ID
#define B04_BUILD_ID "planb55-dev"
#endif
