// Copyright (C) 2026 UbiBot Co., Ltd.
// SPDX-License-Identifier: LGPL-3.0-only

// Command device-library-mock-server stands in for the static publishing site
// the desktop app reads (see docs/device-library-update-protocol.md). It
// serves exactly the two files the real hosting serves, at the same paths:
//
//	GET /version.json  manifest (version, sha256, publishedAt, minAppVersion,
//	                   changelog, modelCount, commandCount)
//	GET /devices.json  the device library document, byte for byte as it sits
//	                   in data/devices.json, with an X-Content-SHA256 header
//
// Everything is re-read from disk on every request, so after editing
// data/devices.json (or meta.json) clicking "Check for updates" in the app is
// enough to see the new state -- no restart, no rebuild, no database.
//
// No authentication anywhere: the published files are public by design (the
// library also ships inside every app build). This server exists so that
// scenario can be exercised locally, not because production needs a backend.
package main

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"flag"
	"log"
	"net/http"
	"os"
	"path/filepath"
)

// localizedText mirrors the client's LocalizedText ({zh, en}) -- see
// src/core/device_library.h and docs/device-library-update-protocol.md.
type localizedText struct {
	Zh string `json:"zh"`
	En string `json:"en"`
}

// meta.json holds the manifest fields that devices.json itself doesn't carry
// -- the same split the real data repository uses (version.json next to
// devices.json). Editing this file is how a changelog or a minimum app
// version changes without touching the library.
type meta struct {
	PublishedAt   string        `json:"publishedAt"`
	MinAppVersion string        `json:"minAppVersion"`
	Changelog     localizedText `json:"changelog"`
}

// Just enough of devices.json to fill in the manifest's counts.
type devicesDoc struct {
	Version string            `json:"version"`
	Models  []json.RawMessage `json:"models"`
}

type modelForCounting struct {
	Commands []json.RawMessage `json:"commands"`
}

// versionManifest is what tools/stamp-version.py produces for the published
// site: everything the client needs to decide "is there an update?" and to
// verify the payload it downloads afterwards.
type versionManifest struct {
	Version       string        `json:"version"`
	Sha256        string        `json:"sha256"`
	PublishedAt   string        `json:"publishedAt,omitempty"`
	MinAppVersion string        `json:"minAppVersion,omitempty"`
	ModelCount    int           `json:"modelCount"`
	CommandCount  int           `json:"commandCount"`
	Changelog     localizedText `json:"changelog"`
}

type server struct {
	dataDir string
}

// loadDevices returns the raw bytes plus the decoded summary, so devices.json
// can be served verbatim (its hash has to match what the manifest advertises).
func (s *server) loadDevices() ([]byte, devicesDoc, error) {
	var doc devicesDoc
	raw, err := os.ReadFile(filepath.Join(s.dataDir, "devices.json"))
	if err != nil {
		return nil, doc, err
	}
	if err := json.Unmarshal(raw, &doc); err != nil {
		return nil, doc, err
	}
	return raw, doc, nil
}

func (s *server) loadMeta() (meta, error) {
	var m meta
	raw, err := os.ReadFile(filepath.Join(s.dataDir, "meta.json"))
	if err != nil {
		return m, err
	}
	if err := json.Unmarshal(raw, &m); err != nil {
		return m, err
	}
	return m, nil
}

func (s *server) handleVersion(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "only GET is supported", http.StatusMethodNotAllowed)
		return
	}

	raw, doc, err := s.loadDevices()
	if err != nil {
		log.Printf("GET /version.json: reading devices.json: %v", err)
		http.Error(w, "could not read device library data", http.StatusInternalServerError)
		return
	}
	m, err := s.loadMeta()
	if err != nil {
		// meta.json is optional -- its fields just come back empty.
		log.Printf("GET /version.json: reading meta.json: %v (continuing with defaults)", err)
	}

	// Hash what /devices.json will actually send (the compacted form), so the
	// manifest and the payload can never disagree about whitespace.
	var compact bytes.Buffer
	if err := json.Compact(&compact, raw); err != nil {
		log.Printf("GET /version.json: devices.json is not valid JSON: %v", err)
		http.Error(w, "device library data is not valid JSON", http.StatusInternalServerError)
		return
	}
	sum := sha256.Sum256(compact.Bytes())

	commandCount := 0
	for _, model := range doc.Models {
		var mc modelForCounting
		if err := json.Unmarshal(model, &mc); err == nil {
			commandCount += len(mc.Commands)
		}
	}

	manifest := versionManifest{
		Version:       doc.Version,
		Sha256:        hex.EncodeToString(sum[:]),
		PublishedAt:   m.PublishedAt,
		MinAppVersion: m.MinAppVersion,
		ModelCount:    len(doc.Models),
		CommandCount:  commandCount,
		Changelog:     m.Changelog,
	}
	body, err := json.MarshalIndent(manifest, "", "  ")
	if err != nil {
		http.Error(w, err.Error(), http.StatusInternalServerError)
		return
	}
	log.Printf("GET /version.json -> %s (%s...)", manifest.Version, manifest.Sha256[:12])
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	_, _ = w.Write(append(body, '\n'))
}

func (s *server) handleDevices(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		http.Error(w, "only GET is supported", http.StatusMethodNotAllowed)
		return
	}

	raw, doc, err := s.loadDevices()
	if err != nil {
		log.Printf("GET /devices.json: reading devices.json: %v", err)
		http.Error(w, "could not read device library data", http.StatusInternalServerError)
		return
	}

	var compact bytes.Buffer
	if err := json.Compact(&compact, raw); err != nil {
		log.Printf("GET /devices.json: devices.json is not valid JSON: %v", err)
		http.Error(w, "device library data is not valid JSON", http.StatusInternalServerError)
		return
	}
	body := compact.Bytes()
	sum := sha256.Sum256(body)

	log.Printf("GET /devices.json -> %s (%d models, %d bytes)", doc.Version, len(doc.Models), len(body))
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("X-Content-SHA256", hex.EncodeToString(sum[:]))
	_, _ = w.Write(body)
}

func main() {
	addr := flag.String("addr", ":8980", "address to listen on")
	dataDir := flag.String("data", "./data", "directory containing devices.json and meta.json")
	flag.Parse()

	if _, err := os.Stat(*dataDir); err != nil {
		log.Fatalf("data directory %q not usable: %v", *dataDir, err)
	}

	s := &server{dataDir: *dataDir}
	mux := http.NewServeMux()
	// Same paths and file names as the published static site, so a ".env"
	// pointing here and one pointing at production differ only in host:port.
	mux.HandleFunc("/version.json", s.handleVersion)
	mux.HandleFunc("/devices.json", s.handleDevices)

	log.Printf("device-library mock server listening on %s (data dir: %s)", *addr, *dataDir)
	log.Printf("point the app at it via .env: DEVICE_LIBRARY_API_BASE_URL=http://<this-host>%s", *addr)
	if err := http.ListenAndServe(*addr, mux); err != nil {
		log.Fatal(err)
	}
}
