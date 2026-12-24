package audio

import (
	ipod "ipodbt/iap"
)

// Start begins the digital audio handshake
func Start(tr ipod.CommandWriter) {
	ipod.Send(tr, &GetAccSampleRateCaps{})
}
