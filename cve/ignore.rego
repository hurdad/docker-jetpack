# For trivy --ignore-policy.
package trivy

default ignore = false

# Kernel headers: Ubuntu lists every kernel CVE against them, but no kernel runs from an image.
ignore {
	startswith(input.PkgName, "linux-libc-dev")
}
