package statmodel

// Rows returns the selected columns of data as observation rows, so that
// rows[i][j] is data[cols[j]][i].  Cross-product style computations visit
// every variable of one observation before moving to the next one, and
// keeping each observation together lets those loops stream through
// memory once.
func Rows(data [][]Dtype, cols []int) [][]float64 {

	if len(cols) == 0 {
		return nil
	}

	n := len(data[cols[0]])
	rows := make([][]float64, n)
	for i := range rows {
		r := make([]float64, len(cols))
		for j, c := range cols {
			r[j] = float64(data[c][i])
		}
		rows[i] = r
	}

	return rows
}
