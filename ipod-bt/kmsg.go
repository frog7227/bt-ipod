package main

import (
	"bytes"
	"log"
	"os"
	"strings"
)

// logKernel copies the messages of the kernel into our log. Those of the
// gadget show what the car does before it starts to talk iAP.
func logKernel(all bool) {
	f, err := os.Open("/dev/kmsg")
	if err != nil {
		log.Print(err)
		return
	}
	defer f.Close()
	buf := make([]byte, 8192)
	for {
		n, err := f.Read(buf) // one message each
		if err != nil {
			if strings.Contains(err.Error(), "broken pipe") {
				continue // some were overwritten before we got to them
			}
			log.Printf("kernel log: %v", err)
			return
		}
		if line, ok := parseKmsg(buf[:n]); ok &&
			(all || strings.Contains(line, "ipod-gadget") || strings.Contains(line, "dwc2")) {
			log.Print("kernel: " + line)
		}
	}
}

// parseKmsg turns "6,339,5140900,-;text\n KEY=value\n" into "[5.140900] text"
func parseKmsg(rec []byte) (string, bool) {
	head, text, ok := bytes.Cut(rec, []byte(";"))
	fields := strings.Split(string(head), ",")
	if !ok || len(fields) < 3 {
		return "", false
	}
	text, _, _ = bytes.Cut(text, []byte("\n"))
	us := fields[2]
	for len(us) < 7 {
		us = "0" + us
	}
	return "[" + us[:len(us)-6] + "." + us[len(us)-6:] + "] " + string(text), true
}
