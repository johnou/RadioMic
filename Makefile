APP := dist/RadioMic.app
CONTENTS := $(APP)/Contents
SIGN_IDENTITY ?= -

.PHONY: app run test
app:
	swift build -c release --product RadioMic
	mkdir -p "$(CONTENTS)/MacOS"
	install -m 755 "$$(swift build -c release --show-bin-path)/RadioMic" "$(CONTENTS)/MacOS/RadioMic"
	install -m 644 Resources/Info.plist "$(CONTENTS)/Info.plist"
	codesign --force --sign "$(SIGN_IDENTITY)" --options runtime --entitlements Resources/RadioMic.entitlements "$(APP)"
	codesign --verify --strict "$(APP)"

run: app
	open "$(APP)"

test:
	swift test
