OUT ?= dist/native
APP := $(OUT)/RadioMic.app
DRIVER := $(OUT)/RadioMic.driver
PKG := $(OUT)/RadioMic.pkg
CONTENTS := $(APP)/Contents
SIGN_IDENTITY ?= -
SIGN_TIMESTAMP := $(if $(filter -,$(SIGN_IDENTITY)),--timestamp=none,--timestamp)
INSTALLER_IDENTITY ?=

.PHONY: app driver package release-package run test parity
app:
	swift build -c release --product RadioMic
	mkdir -p "$(CONTENTS)/MacOS" "$(CONTENTS)/Resources"
	install -m 755 "$$(swift build -c release --show-bin-path)/RadioMic" "$(CONTENTS)/MacOS/RadioMic"
	install -m 644 Resources/Info.plist "$(CONTENTS)/Info.plist"
	install -m 755 macos/package/uninstall "$(CONTENTS)/Resources/uninstall"
	codesign --force --sign "$(SIGN_IDENTITY)" $(SIGN_TIMESTAMP) --options runtime --entitlements Resources/RadioMic.entitlements "$(APP)"
	codesign --verify --strict "$(APP)"

driver:
	./macos/driver/build.sh "$(DRIVER)"
	codesign --force --sign "$(SIGN_IDENTITY)" $(SIGN_TIMESTAMP) --options runtime "$(DRIVER)"
	codesign --verify --strict "$(DRIVER)"

package: app driver
	INSTALLER_IDENTITY="$(INSTALLER_IDENTITY)" ./macos/package/build.sh "$(APP)" "$(DRIVER)" "$(PKG)"

release-package:
	@case "$(SIGN_IDENTITY)" in "Developer ID Application:"*) ;; *) echo "Set SIGN_IDENTITY to Developer ID Application identity"; exit 2;; esac
	@case "$(INSTALLER_IDENTITY)" in "Developer ID Installer:"*) ;; *) echo "Set INSTALLER_IDENTITY to Developer ID Installer identity"; exit 2;; esac
	@test -n "$(NOTARY_PROFILE)" || { echo "Set NOTARY_PROFILE"; exit 2; }
	$(MAKE) package
	NOTARY_PROFILE="$(NOTARY_PROFILE)" ./macos/package/notarize.sh "$(PKG)"

run: app
	open "$(APP)"

parity:
	mkdir -p .build/portable
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -ISources/RadioDSP/include Tests/PortableDSP/parity.c Sources/RadioDSP/RadioDSP.c -lm -o .build/portable/parity
	.build/portable/parity Tests/PortableDSP/1.0.2.pcm

test: parity
	swift test
	./macos/driver/tests/test.sh
