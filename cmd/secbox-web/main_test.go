package main

import (
	"bytes"
	"encoding/json"
	"mime/multipart"
	"net/http"
	"net/http/httptest"
	"testing"
)

func multipartRequest(t *testing.T, field, filename string, content []byte, fields map[string]string) *http.Request {
	t.Helper()
	var body bytes.Buffer
	mw := multipart.NewWriter(&body)
	for k, v := range fields {
		if err := mw.WriteField(k, v); err != nil {
			t.Fatal(err)
		}
	}
	part, err := mw.CreateFormFile(field, filename)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := part.Write(content); err != nil {
		t.Fatal(err)
	}
	if err := mw.Close(); err != nil {
		t.Fatal(err)
	}
	req := httptest.NewRequest(http.MethodPost, "/api/"+field, &body)
	req.Header.Set("Content-Type", mw.FormDataContentType())
	return req
}

func TestKeygenHandler(t *testing.T) {
	req := httptest.NewRequest(http.MethodPost, "/api/keygen", nil)
	rec := httptest.NewRecorder()
	handleKeygen(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("status = %d", rec.Code)
	}
	var resp map[string]string
	if err := json.Unmarshal(rec.Body.Bytes(), &resp); err != nil {
		t.Fatal(err)
	}
	if len(resp["key"]) != 64 {
		t.Fatalf("key length = %d, want 64 hex chars", len(resp["key"]))
	}
}

func TestEncryptDecryptHandlerRoundTrip(t *testing.T) {
	plain := bytes.Repeat([]byte("H"), 2*64*1024+17)
	keyReq := httptest.NewRequest(http.MethodPost, "/api/keygen", nil)
	keyRec := httptest.NewRecorder()
	handleKeygen(keyRec, keyReq)
	var keyResp map[string]string
	if err := json.Unmarshal(keyRec.Body.Bytes(), &keyResp); err != nil {
		t.Fatal(err)
	}
	key := keyResp["key"]

	encReq := multipartRequest(t, "file", "doc.txt", plain, map[string]string{"key": key, "name": "doc.txt"})
	encRec := httptest.NewRecorder()
	handleEncrypt(encRec, encReq)
	if encRec.Code != http.StatusOK {
		t.Fatalf("encrypt status = %d body=%s", encRec.Code, encRec.Body.String())
	}
	containerBytes := encRec.Body.Bytes()
	if string(containerBytes[:8]) != "SECBX100" {
		t.Fatal("missing container magic")
	}

	decReq := multipartRequest(t, "container", "doc.txt.secbox", containerBytes,
		map[string]string{"key": key, "name": "doc.txt"})
	decRec := httptest.NewRecorder()
	handleDecrypt(decRec, decReq)
	if decRec.Code != http.StatusOK {
		t.Fatalf("decrypt status = %d body=%s", decRec.Code, decRec.Body.String())
	}
	if !bytes.Equal(decRec.Body.Bytes(), plain) {
		t.Fatal("decrypted plaintext mismatch")
	}
	if decRec.Header().Get("Content-Type") != "application/octet-stream" {
		t.Fatal("plaintext must be served as an octet stream only after verification")
	}
}

func TestDecryptHandlerRejectsAttackWithoutPlaintext(t *testing.T) {
	plain := bytes.Repeat([]byte("A"), 64*1024+5)
	keyReq := httptest.NewRequest(http.MethodPost, "/api/keygen", nil)
	keyRec := httptest.NewRecorder()
	handleKeygen(keyRec, keyReq)
	var keyResp map[string]string
	json.Unmarshal(keyRec.Body.Bytes(), &keyResp)
	key := keyResp["key"]

	encReq := multipartRequest(t, "file", "a.txt", plain, map[string]string{"key": key})
	encRec := httptest.NewRecorder()
	handleEncrypt(encRec, encReq)
	containerBytes := encRec.Body.Bytes()

	// Remove the closing manifest: prefix records are still individually
	// valid, but no plaintext may be published.
	manifestLen := 17 + 16 + 16 // header + manifest plaintext + GCM tag
	tampered := containerBytes[:len(containerBytes)-manifestLen]

	decReq := multipartRequest(t, "container", "att.secbox", tampered, map[string]string{"key": key})
	decRec := httptest.NewRecorder()
	handleDecrypt(decRec, decReq)
	if decRec.Code != http.StatusUnprocessableEntity {
		t.Fatalf("attack status = %d, want 422", decRec.Code)
	}
	if decRec.Body.Len() == 0 || decRec.Header().Get("Content-Type") != "application/json" {
		t.Fatal("failure must return a JSON error, never plaintext")
	}
}

func TestDecryptHandlerEmptyFile(t *testing.T) {
	keyReq := httptest.NewRequest(http.MethodPost, "/api/keygen", nil)
	keyRec := httptest.NewRecorder()
	handleKeygen(keyRec, keyReq)
	var keyResp map[string]string
	json.Unmarshal(keyRec.Body.Bytes(), &keyResp)
	key := keyResp["key"]

	encReq := multipartRequest(t, "file", "empty.txt", []byte{}, map[string]string{"key": key})
	encRec := httptest.NewRecorder()
	handleEncrypt(encRec, encReq)
	if encRec.Code != http.StatusOK {
		t.Fatalf("empty encrypt status = %d", encRec.Code)
	}

	decReq := multipartRequest(t, "container", "empty.txt.secbox", encRec.Body.Bytes(),
		map[string]string{"key": key, "name": "empty.txt"})
	decRec := httptest.NewRecorder()
	handleDecrypt(decRec, decReq)
	if decRec.Code != http.StatusOK {
		t.Fatalf("empty decrypt status = %d body=%s", decRec.Code, decRec.Body.String())
	}
	if decRec.Body.Len() != 0 {
		t.Fatalf("empty plaintext has %d bytes, want 0", decRec.Body.Len())
	}
}
