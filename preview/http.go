package preview

import (
	"encoding/json"
	"net/http"
)

// Handler is the local preview endpoint. Tenant is supplied by the host app's
// routing/authentication layer; it is not taken from the JSON body.
type Handler struct {
	Service Service
	Tenant  string
}

func (h Handler) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		w.WriteHeader(http.StatusMethodNotAllowed)
		return
	}
	var req struct {
		Name string
		Vars map[string]string
	}
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		http.Error(w, err.Error(), http.StatusBadRequest)
		return
	}
	result, err := h.Service.Preview(h.Tenant, req.Name, req.Vars)
	if err != nil {
		http.Error(w, err.Error(), http.StatusUnprocessableEntity)
		return
	}
	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(result)
}
