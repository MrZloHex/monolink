module github.com/MrZloHex/monolink/marshal

go 1.24.0

// The root module is the workspace's while developing (monolink.work); a release raises this to the monolink tag it is cut with.
require github.com/MrZloHex/monolink v1.0.0

require (
	github.com/gorilla/websocket v1.5.4-0.20240701034025-d67f41855da4 // indirect
	golang.org/x/net v0.26.0 // indirect
)
