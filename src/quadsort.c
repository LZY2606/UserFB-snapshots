// quadsort 1.2.1.3 - Igor van den Hoven ivdhoven@gmail.com

// the next seven functions are used for sorting 0 to 31 elements

void FUNC(parity_swap_four)(VAR *array, CMPFUNC *cmp)
{
	VAR tmp, *pta = array;
	size_t x;

	branchless_swap(pta, tmp, x, cmp); pta += 2;
	branchless_swap(pta, tmp, x, cmp); pta--;

	if (cmp(pta, pta + 1) > 0)
	{
		tmp = pta[0]; pta[0] = pta[1]; pta[1] = tmp; pta--;

		branchless_swap(pta, tmp, x, cmp); pta += 2;
		branchless_swap(pta, tmp, x, cmp); pta--;
		branchless_swap(pta, tmp, x, cmp);
	}
}

void FUNC(parity_swap_five)(VAR *array, CMPFUNC *cmp)
{
	VAR tmp, *pta = array;
	size_t x, y;

	branchless_swap(pta, tmp, x, cmp); pta += 2;
	branchless_swap(pta, tmp, x, cmp); pta -= 1;
	branchless_swap(pta, tmp, x, cmp); pta += 2;
	branchless_swap(pta, tmp, y, cmp); pta = array;

	if (x + y)
	{
		branchless_swap(pta, tmp, x, cmp); pta += 2;
		branchless_swap(pta, tmp, x, cmp); pta -= 1;
		branchless_swap(pta, tmp, x, cmp); pta += 2;
		branchless_swap(pta, tmp, x, cmp); pta = array;
		branchless_swap(pta, tmp, x, cmp); pta += 2;
		branchless_swap(pta, tmp, x, cmp); pta -= 1;
	}
}

void FUNC(parity_swap_six)(VAR *array, VAR *swap, CMPFUNC *cmp)
{
	VAR tmp, *pta = array, *ptl, *ptr;
	size_t x, y;

	branchless_swap(pta, tmp, x, cmp); pta++;
	branchless_swap(pta, tmp, x, cmp); pta += 3;
	branchless_swap(pta, tmp, x, cmp); pta--;
	branchless_swap(pta, tmp, x, cmp); pta = array;

	if (cmp(pta + 2, pta + 3) <= 0)
	{
		branchless_swap(pta, tmp, x, cmp); pta += 4;
		branchless_swap(pta, tmp, x, cmp);
		return;
	}
	x = cmp(pta, pta + 1) > 0; y = !x; swap[0] = pta[x]; swap[1] = pta[y]; swap[2] = pta[2]; pta += 4;
	x = cmp(pta, pta + 1) > 0; y = !x; swap[4] = pta[x]; swap[5] = pta[y]; swap[3] = pta[-1];

	pta = array; ptl = swap; ptr = swap + 3;

	head_branchless_merge(pta, x, ptl, ptr, cmp);
	head_branchless_merge(pta, x, ptl, ptr, cmp);
	head_branchless_merge(pta, x, ptl, ptr, cmp);

	pta = array + 5; ptl = swap + 2; ptr = swap + 5;

	tail_branchless_merge(pta, y, ptl, ptr, cmp);
	tail_branchless_merge(pta, y, ptl, ptr, cmp);
	*pta = cmp(ptl, ptr)  > 0 ? *ptl : *ptr;
}

void FUNC(parity_swap_seven)(VAR *array, VAR *swap, CMPFUNC *cmp)
{
	VAR tmp, *pta = array, *ptl, *ptr;
	size_t x, y;

	branchless_swap(pta, tmp, x, cmp); pta += 2;
	branchless_swap(pta, tmp, x, cmp); pta += 2;
	branchless_swap(pta, tmp, x, cmp); pta -= 3;
	branchless_swap(pta, tmp, y, cmp); pta += 2;
	branchless_swap(pta, tmp, x, cmp); pta += 2; y += x;
	branchless_swap(pta, tmp, x, cmp); pta -= 1; y += x;

	if (y == 0) return;

	branchless_swap(pta, tmp, x, cmp); pta = array;

	x = cmp(pta, pta + 1) > 0; swap[0] = pta[x]; swap[1] = pta[!x]; swap[2] = pta[2]; pta += 3;
	x = cmp(pta, pta + 1) > 0; swap[3] = pta[x]; swap[4] = pta[!x]; pta += 2;
	x = cmp(pta, pta + 1) > 0; swap[5] = pta[x]; swap[6] = pta[!x];

	pta = array; ptl = swap; ptr = swap + 3;

	head_branchless_merge(pta, x, ptl, ptr, cmp);
	head_branchless_merge(pta, x, ptl, ptr, cmp);
	head_branchless_merge(pta, x, ptl, ptr, cmp);

	pta = array + 6; ptl = swap + 2; ptr = swap + 6;

	tail_branchless_merge(pta, y, ptl, ptr, cmp);
	tail_branchless_merge(pta, y, ptl, ptr, cmp);
	tail_branchless_merge(pta, y, ptl, ptr, cmp);
	*pta = cmp(ptl, ptr) > 0 ? *ptl : *ptr;
}

void FUNC(tiny_sort)(VAR *array, VAR *swap, size_t nmemb, CMPFUNC *cmp)
{
	VAR tmp;
	size_t x;

	switch (nmemb)
	{
		case 0:
		case 1:
			return;
		case 2:
			branchless_swap(array, tmp, x, cmp);
			return;
		case 3:
			branchless_swap(array, tmp, x, cmp); array++;
			branchless_swap(array, tmp, x, cmp); array--;
			branchless_swap(array, tmp, x, cmp);
			return;
		case 4:
			FUNC(parity_swap_four)(array, cmp);
			return;
		case 5:
			FUNC(parity_swap_five)(array, cmp);
			return;
		case 6:
			FUNC(parity_swap_six)(array, swap, cmp);
			return;
		case 7:
			FUNC(parity_swap_seven)(array, swap, cmp);
			return;
	}
}

// left must be equal or one smaller than right

void FUNC(parity_merge)(VAR *dest, VAR *from, size_t left, size_t right, CMPFUNC *cmp)
{
	VAR *ptl, *ptr, *tpl, *tpr, *tpd, *ptd;
#if !defined __clang__
	size_t x, y;
#endif
	ptl = from;
	ptr = from + left;
	ptd = dest;
	tpl = ptr - 1;
	tpr = tpl + right;
	tpd = dest + left + right - 1;

	if (left < right)
	{
		*ptd++ = cmp(ptl, ptr) <= 0 ? *ptl++ : *ptr++;
	}
	*ptd++ = cmp(ptl, ptr) <= 0 ? *ptl++ : *ptr++;

#if !defined cmp && !defined __clang__ // cache limit workaround for gcc
	if (left > QUAD_CACHE)
	{
		while (--left)
		{
			*ptd++ = cmp(ptl, ptr) <= 0 ? *ptl++ : *ptr++;
			*tpd-- = cmp(tpl, tpr)  > 0 ? *tpl-- : *tpr--;
		}
	}
	else
#endif
	{
		while (--left)
		{
			head_branchless_merge(ptd, x, ptl, ptr, cmp);
			tail_branchless_merge(tpd, y, tpl, tpr, cmp);
		}
	}
	*tpd = cmp(tpl, tpr)  > 0 ? *tpl : *tpr;
}

void FUNC(tail_swap)(VAR *array, VAR *swap, size_t nmemb, CMPFUNC *cmp)
{
	if (nmemb < 8)
	{
		FUNC(tiny_sort)(array, swap, nmemb, cmp);
		return;
	}
	size_t quad1, quad2, quad3, quad4, half1, half2;

	half1 = nmemb / 2;
	quad1 = half1 / 2;
	quad2 = half1 - quad1;
	half2 = nmemb - half1;
	quad3 = half2 / 2;
	quad4 = half2 - quad3;

	VAR *pta = array;

	FUNC(tail_swap)(pta, swap, quad1, cmp); pta += quad1;
	FUNC(tail_swap)(pta, swap, quad2, cmp); pta += quad2;
	FUNC(tail_swap)(pta, swap, quad3, cmp); pta += quad3;
	FUNC(tail_swap)(pta, swap, quad4, cmp);

	if (cmp(array + quad1 - 1, array + quad1) <= 0 && cmp(array + half1 - 1, array + half1) <= 0 && cmp(pta - 1, pta) <= 0)
	{
		return;
	}
	FUNC(parity_merge)(swap, array, quad1, quad2, cmp);
	FUNC(parity_merge)(swap + half1, array + half1, quad3, quad4, cmp);
	FUNC(parity_merge)(array, swap, half1, half2, cmp);
}

// the next three functions create sorted blocks of 32 elements

void FUNC(quad_reversal)(VAR *pta, VAR *ptz)
{
	VAR *ptb, *pty, tmp1, tmp2;

	size_t loop = (ptz - pta) / 2;

	ptb = pta + loop;
	pty = ptz - loop;

	if (loop % 2 == 0)
	{
		tmp2 = *ptb; *ptb-- = *pty; *pty++ = tmp2; loop--;
	}

	loop /= 2;

	do
	{
		tmp1 = *pta; *pta++ = *ptz; *ptz-- = tmp1;
		tmp2 = *ptb; *ptb-- = *pty; *pty++ = tmp2;
	}
	while (loop--);
}

void FUNC(quad_swap_merge)(VAR *array, VAR *swap, CMPFUNC *cmp)
{
	VAR *pts, *ptl, *ptr;
#if !defined __clang__
	size_t x;
#endif
	parity_merge_two(array + 0, swap + 0, x, ptl, ptr, pts, cmp);
	parity_merge_two(array + 4, swap + 4, x, ptl, ptr, pts, cmp);

	parity_merge_four(swap, array, x, ptl, ptr, pts, cmp);
}

void FUNC(tail_merge)(VAR *array, VAR *swap, size_t swap_size, size_t nmemb, size_t block, CMPFUNC *cmp);

size_t FUNC(quad_swap)(VAR *array, size_t nmemb, CMPFUNC *cmp)
{
	VAR tmp, swap[32];
	size_t count;
	VAR *pta, *pts;
	unsigned char v1, v2, v3, v4, x;
	pta = array;

	count = nmemb / 8;

	while (count--)
	{
		v1 = cmp(pta + 0, pta + 1) > 0;
		v2 = cmp(pta + 2, pta + 3) > 0;
		v3 = cmp(pta + 4, pta + 5) > 0;
		v4 = cmp(pta + 6, pta + 7) > 0;

		switch (v1 + v2 * 2 + v3 * 4 + v4 * 8)
		{
			case 0:
				if (cmp(pta + 1, pta + 2) <= 0 && cmp(pta + 3, pta + 4) <= 0 && cmp(pta + 5, pta + 6) <= 0)
				{
					goto ordered;
				}
				FUNC(quad_swap_merge)(pta, swap, cmp);
				break;

			case 15:
				if (cmp(pta + 1, pta + 2) > 0 && cmp(pta + 3, pta + 4) > 0 && cmp(pta + 5, pta + 6) > 0)
				{
					pts = pta;
					goto reversed;
				}

			default:
			not_ordered:
				x = !v1; tmp = pta[x]; pta[0] = pta[v1]; pta[1] = tmp; pta += 2;
				x = !v2; tmp = pta[x]; pta[0] = pta[v2]; pta[1] = tmp; pta += 2;
				x = !v3; tmp = pta[x]; pta[0] = pta[v3]; pta[1] = tmp; pta += 2;
				x = !v4; tmp = pta[x]; pta[0] = pta[v4]; pta[1] = tmp; pta -= 6;

				FUNC(quad_swap_merge)(pta, swap, cmp);
		}
		pta += 8;

		continue;

		ordered:

		pta += 8;

		if (count--)
		{
			if ((v1 = cmp(pta + 0, pta + 1) > 0) | (v2 = cmp(pta + 2, pta + 3) > 0) | (v3 = cmp(pta + 4, pta + 5) > 0) | (v4 = cmp(pta + 6, pta + 7) > 0))
			{
				if (v1 + v2 + v3 + v4 == 4 && cmp(pta + 1, pta + 2) > 0 && cmp(pta + 3, pta + 4) > 0 && cmp(pta + 5, pta + 6) > 0)
				{
					pts = pta;
					goto reversed;
				}
				goto not_ordered;
			}
			if (cmp(pta + 1, pta + 2) <= 0 && cmp(pta + 3, pta + 4) <= 0 && cmp(pta + 5, pta + 6) <= 0)
			{
				goto ordered;
			}
			FUNC(quad_swap_merge)(pta, swap, cmp);
			pta += 8;
			continue;
		}
		break;

		reversed:

		pta += 8;

		if (count--)
		{
			if ((v1 = cmp(pta + 0, pta + 1) <= 0) | (v2 = cmp(pta + 2, pta + 3) <= 0) | (v3 = cmp(pta + 4, pta + 5) <= 0) | (v4 = cmp(pta + 6, pta + 7) <= 0))
			{
				// not reversed
			}
			else
			{
				if (cmp(pta - 1, pta) > 0 && cmp(pta + 1, pta + 2) > 0 && cmp(pta + 3, pta + 4) > 0 && cmp(pta + 5, pta + 6) > 0)
				{
					goto reversed;
				}
			}
			FUNC(quad_reversal)(pts, pta - 1);

			if (v1 + v2 + v3 + v4 == 4 && cmp(pta + 1, pta + 2) <= 0 && cmp(pta + 3, pta + 4) <= 0 && cmp(pta + 5, pta + 6) <= 0)
			{
				goto ordered;
			}
			if (v1 + v2 + v3 + v4 == 0 && cmp(pta + 1, pta + 2)  > 0 && cmp(pta + 3, pta + 4)  > 0 && cmp(pta + 5, pta + 6)  > 0)
			{
				pts = pta;
				goto reversed;
			}

			x = !v1; tmp = pta[v1]; pta[0] = pta[x]; pta[1] = tmp; pta += 2;
			x = !v2; tmp = pta[v2]; pta[0] = pta[x]; pta[1] = tmp; pta += 2;
			x = !v3; tmp = pta[v3]; pta[0] = pta[x]; pta[1] = tmp; pta += 2;
			x = !v4; tmp = pta[v4]; pta[0] = pta[x]; pta[1] = tmp; pta -= 6;

			if (cmp(pta + 1, pta + 2) > 0 || cmp(pta + 3, pta + 4) > 0 || cmp(pta + 5, pta + 6) > 0)
			{
				FUNC(quad_swap_merge)(pta, swap, cmp);
			}
			pta += 8;
			continue;
		}

		switch (nmemb % 8)
		{
			case 7: if (cmp(pta + 5, pta + 6) <= 0) break;
			case 6: if (cmp(pta + 4, pta + 5) <= 0) break;
			case 5: if (cmp(pta + 3, pta + 4) <= 0) break;
			case 4: if (cmp(pta + 2, pta + 3) <= 0) break;
			case 3: if (cmp(pta + 1, pta + 2) <= 0) break;
			case 2: if (cmp(pta + 0, pta + 1) <= 0) break;
			case 1: if (cmp(pta - 1, pta + 0) <= 0) break;
			case 0:
				FUNC(quad_reversal)(pts, pta + nmemb % 8 - 1);

				if (pts == array)
				{
					return 1;
				}
				goto reverse_end;
		}
		FUNC(quad_reversal)(pts, pta - 1);
		break;
	}
	FUNC(tail_swap)(pta, swap, nmemb % 8, cmp);

	reverse_end:

	pta = array;

	for (count = nmemb / 32 ; count-- ; pta += 32)
	{
		if (cmp(pta + 7, pta + 8) <= 0 && cmp(pta + 15, pta + 16) <= 0 && cmp(pta + 23, pta + 24) <= 0)
		{
			continue;
		}
		FUNC(parity_merge)(swap, pta, 8, 8, cmp);
		FUNC(parity_merge)(swap + 16, pta + 16, 8, 8, cmp);
		FUNC(parity_merge)(pta, swap, 16, 16, cmp);
	}

	if (nmemb % 32 > 8)
	{
		FUNC(tail_merge)(pta, swap, 32, nmemb % 32, 8, cmp);
	}
	return 0;
}

// The next six functions are quad merge support routines

void FUNC(cross_merge)(VAR *dest, VAR *from, size_t left, size_t right, CMPFUNC *cmp)
{
	VAR *ptl, *tpl, *ptr, *tpr, *ptd, *tpd;
	size_t loop;
#if !defined __clang__
	size_t x, y;
#endif
	ptl = from;
	ptr = from + left;
	tpl = ptr - 1;
	tpr = tpl + right;

	if (left + 1 >= right && right >= left && left >= 32)
	{
		if (cmp(ptl + 15, ptr) > 0 && cmp(ptl, ptr + 15) <= 0 && cmp(tpl, tpr - 15) > 0 && cmp(tpl - 15, tpr) <= 0)
		{
			FUNC(parity_merge)(dest, from, left, right, cmp);
			return;
		}
	}
	ptd = dest;
	tpd = dest + left + right - 1;

	while (1)
	{
		if (tpl - ptl > 8)
		{
			ptl8_ptr: if (cmp(ptl + 7, ptr) <= 0)
			{
				memcpy(ptd, ptl, 8 * sizeof(VAR)); ptd += 8; ptl += 8;

				if (tpl - ptl > 8) {goto ptl8_ptr;} continue;
			}

			tpl8_tpr: if (cmp(tpl - 7, tpr) > 0)
			{
				tpd -= 7; tpl -= 7; memcpy(tpd--, tpl--, 8 * sizeof(VAR));

				if (tpl - ptl > 8) {goto tpl8_tpr;} continue;
			}
		}

		if (tpr - ptr > 8)
		{
			ptl_ptr8: if (cmp(ptl, ptr + 7) > 0)
			{
				memcpy(ptd, ptr, 8 * sizeof(VAR)); ptd += 8; ptr += 8;

				if (tpr - ptr > 8) {goto ptl_ptr8;} continue;
			}

			tpl_tpr8: if (cmp(tpl, tpr - 7) <= 0)
			{
				tpd -= 7; tpr -= 7; memcpy(tpd--, tpr--, 8 * sizeof(VAR));

				if (tpr - ptr > 8) {goto tpl_tpr8;} continue;
			}
		}

		if (tpd - ptd < 16)
		{
			break;
		}

#if !defined cmp && !defined __clang__
		if (left > QUAD_CACHE)
		{
			loop = 8; do
			{
				*ptd++ = cmp(ptl, ptr) <= 0 ? *ptl++ : *ptr++;
				*tpd-- = cmp(tpl, tpr)  > 0 ? *tpl-- : *tpr--;
			}
			while (--loop);
		}
		else
#endif
		{
			loop = 8; do
			{
				head_branchless_merge(ptd, x, ptl, ptr, cmp);
				tail_branchless_merge(tpd, y, tpl, tpr, cmp);
			}
			while (--loop);
		}
	}

	while (ptl <= tpl && ptr <= tpr)
	{
		*ptd++ = cmp(ptl, ptr) <= 0 ? *ptl++ : *ptr++;
	}
	while (ptl <= tpl)
	{
		*ptd++ = *ptl++;
	}
	while (ptr <= tpr)
	{
		*ptd++ = *ptr++;
	}
}

void FUNC(quad_merge_block)(VAR *array, VAR *swap, size_t block, CMPFUNC *cmp)
{
	VAR *pt1, *pt2, *pt3;
	size_t block_x_2 = block * 2;

	pt1 = array + block;
	pt2 = pt1 + block;
	pt3 = pt2 + block;

	switch ((cmp(pt1 - 1, pt1) <= 0) | (cmp(pt3 - 1, pt3) <= 0) * 2)
	{
		case 0:
			FUNC(cross_merge)(swap, array, block, block, cmp);
			FUNC(cross_merge)(swap + block_x_2, pt2, block, block, cmp);
			break;
		case 1:
			memcpy(swap, array, block_x_2 * sizeof(VAR));
			FUNC(cross_merge)(swap + block_x_2, pt2, block, block, cmp);
			break;
		case 2:
			FUNC(cross_merge)(swap, array, block, block, cmp);
			memcpy(swap + block_x_2, pt2, block_x_2 * sizeof(VAR));
			break;
		case 3:
			if (cmp(pt2 - 1, pt2) <= 0)
				return;
			memcpy(swap, array, block_x_2 * 2 * sizeof(VAR));
	}
	FUNC(cross_merge)(array, swap, block_x_2, block_x_2, cmp);
}

size_t FUNC(quad_merge)(VAR *array, VAR *swap, size_t swap_size, size_t nmemb, size_t block, CMPFUNC *cmp)
{
	VAR *pta, *pte;

	pte = array + nmemb;

	block *= 4;

	while (block <= nmemb && block <= swap_size)
	{
		pta = array;

		do
		{
			FUNC(quad_merge_block)(pta, swap, block / 4, cmp);

			pta += block;
		}
		while (pta + block <= pte);

		FUNC(tail_merge)(pta, swap, swap_size, pte - pta, block / 4, cmp);

		block *= 4;
	}

	FUNC(tail_merge)(array, swap, swap_size, nmemb, block / 4, cmp);

	return block / 2;
}

void FUNC(partial_forward_merge)(VAR *array, VAR *swap, size_t swap_size, size_t nmemb, size_t block, CMPFUNC *cmp)
{
	VAR *ptl, *ptr, *tpl, *tpr;
	size_t x;

	if (nmemb == block)
	{
		return;
	}

	ptr = array + block;
	tpr = array + nmemb - 1;

	if (cmp(ptr - 1, ptr) <= 0)
	{
		return;
	}

	memcpy(swap, array, block * sizeof(VAR));

	ptl = swap;
	tpl = swap + block - 1;

	while (ptl < tpl - 1 && ptr < tpr - 1)
	{
		ptr2: if (cmp(ptl, ptr + 1) > 0)
		{
			*array++ = *ptr++; *array++ = *ptr++;

			if (ptr < tpr - 1) {goto ptr2;} break;
		}
		if (cmp(ptl + 1, ptr) <= 0)
		{
			*array++ = *ptl++; *array++ = *ptl++;

			if (ptl < tpl - 1) {goto ptl2;} break;
		}

		goto cross_swap;

		ptl2: if (cmp(ptl + 1, ptr) <= 0)
		{
			*array++ = *ptl++; *array++ = *ptl++;

			if (ptl < tpl - 1) {goto ptl2;} break;
		}

		if (cmp(ptl, ptr + 1) > 0)
		{
			*array++ = *ptr++; *array++ = *ptr++;

			if (ptr < tpr - 1) {goto ptr2;} break;
		}

		cross_swap:

		x = cmp(ptl, ptr) <= 0; array[x] = *ptr; ptr += 1; array[!x] = *ptl; ptl += 1; array += 2;
		head_branchless_merge(array, x, ptl, ptr, cmp);
	}

	while (ptl <= tpl && ptr <= tpr)
	{
		*array++ = cmp(ptl, ptr) <= 0 ? *ptl++ : *ptr++;
	}

	while (ptl <= tpl)
	{
		*array++ = *ptl++;
	}
}

void FUNC(partial_backward_merge)(VAR *array, VAR *swap, size_t swap_size, size_t nmemb, size_t block, CMPFUNC *cmp)
{
	VAR *tpl, *tpa, *tpr;
	size_t right, loop, x;

	if (nmemb == block)
	{
		return;
	}

	tpl = array + block - 1;
	tpa = array + nmemb - 1;

	if (cmp(tpl, tpl + 1) <= 0)
	{
		return;
	}

	right = nmemb - block;

	if (nmemb <= swap_size && right >= 64)
	{
		FUNC(cross_merge)(swap, array, block, right, cmp);

		memcpy(array, swap, nmemb * sizeof(VAR));

		return;
	}

	memcpy(swap, array + block, right * sizeof(VAR));

	tpr = swap + right - 1;

	while (tpl > array + 16 && tpr > swap + 16)
	{
		tpl_tpr16: if (cmp(tpl, tpr - 15) <= 0)
		{
			loop = 16; do *tpa-- = *tpr--; while (--loop);

			if (tpr > swap + 16) {goto tpl_tpr16;} break;
		}

		tpl16_tpr: if (cmp(tpl - 15, tpr) > 0)
		{
			loop = 16; do *tpa-- = *tpl--; while (--loop);
			
			if (tpl > array + 16) {goto tpl16_tpr;} break;
		}
		loop = 8; do
		{
			if (cmp(tpl, tpr - 1) <= 0)
			{
				*tpa-- = *tpr--; *tpa-- = *tpr--;
			}
			else if (cmp(tpl - 1, tpr) > 0)
			{
				*tpa-- = *tpl--; *tpa-- = *tpl--;
			}
			else
			{
				x = cmp(tpl, tpr) <= 0; tpa--; tpa[x] = *tpr; tpr -= 1; tpa[!x] = *tpl; tpl -= 1; tpa--;
				tail_branchless_merge(tpa, x, tpl, tpr, cmp);
			}
		}
		while (--loop);
	}

	while (tpr > swap + 1 && tpl > array + 1)
	{
		tpr2: if (cmp(tpl, tpr - 1) <= 0)
		{
			*tpa-- = *tpr--; *tpa-- = *tpr--;
			
			if (tpr > swap + 1) {goto tpr2;} break;
		}

		if (cmp(tpl - 1, tpr) > 0)
		{
			*tpa-- = *tpl--; *tpa-- = *tpl--;

			if (tpl > array + 1) {goto tpl2;} break;
		}
		goto cross_swap;

		tpl2: if (cmp(tpl - 1, tpr) > 0)
		{
			*tpa-- = *tpl--; *tpa-- = *tpl--;

			if (tpl > array + 1) {goto tpl2;} break;
		}

		if (cmp(tpl, tpr - 1) <= 0)
		{
			*tpa-- = *tpr--; *tpa-- = *tpr--;
			
			if (tpr > swap + 1) {goto tpr2;} break;
		}
		cross_swap:

		x = cmp(tpl, tpr) <= 0; tpa--; tpa[x] = *tpr; tpr -= 1; tpa[!x] = *tpl; tpl -= 1; tpa--;
		tail_branchless_merge(tpa, x, tpl, tpr, cmp);
	}

	while (tpr >= swap && tpl >= array)
	{
		*tpa-- = cmp(tpl, tpr) > 0 ? *tpl-- : *tpr--;
	}

	while (tpr >= swap)
	{
		*tpa-- = *tpr--;
	}
}

void FUNC(tail_merge)(VAR *array, VAR *swap, size_t swap_size, size_t nmemb, size_t block, CMPFUNC *cmp)
{
	VAR *pta, *pte;

	pte = array + nmemb;

	while (block < nmemb && block <= swap_size)
	{
		for (pta = array ; pta + block < pte ; pta += block * 2)
		{
			if (pta + block * 2 < pte)
			{
				FUNC(partial_backward_merge)(pta, swap, swap_size, block * 2, block, cmp);

				continue;
			}
			FUNC(partial_backward_merge)(pta, swap, swap_size, pte - pta, block, cmp);

			break;
		}
		block *= 2;
	}
}

// the next four functions provide in-place rotate merge support

void FUNC(trinity_rotation)(VAR *array, VAR *swap, size_t swap_size, size_t nmemb, size_t left)
{
	VAR temp;
	size_t bridge, right = nmemb - left;

	if (swap_size > 65536)
	{
		swap_size = 65536;
	}

	if (left < right)
	{
		if (left <= swap_size)
		{
			memcpy(swap, array, left * sizeof(VAR));
			memmove(array, array + left, right * sizeof(VAR));
			memcpy(array + right, swap, left * sizeof(VAR));
		}
		else
		{
			VAR *pta, *ptb, *ptc, *ptd;

			pta = array;
			ptb = pta + left;

			bridge = right - left;

			if (bridge <= swap_size && bridge > 3)
			{
				ptc = pta + right;
				ptd = ptc + left;

				memcpy(swap, ptb, bridge * sizeof(VAR));

				while (left--)
				{
					*--ptc = *--ptd; *ptd = *--ptb;
				}
				memcpy(pta, swap, bridge * sizeof(VAR));
			}
			else
			{
				ptc = ptb;
				ptd = ptc + right;

				bridge = left / 2;

				while (bridge--)
				{
					temp = *--ptb; *ptb = *pta; *pta++ = *ptc; *ptc++ = *--ptd; *ptd = temp;
				}

				bridge = (ptd - ptc) / 2;

				while (bridge--)
				{
					temp = *ptc; *ptc++ = *--ptd; *ptd = *pta; *pta++ = temp;
				}

				bridge = (ptd - pta) / 2;

				while (bridge--)
				{
					temp = *pta; *pta++ = *--ptd; *ptd = temp;
				}
			}
		}
	}
	else if (right < left)
	{
		if (right <= swap_size)
		{
			memcpy(swap, array + left, right * sizeof(VAR));
			memmove(array + right, array, left * sizeof(VAR));
			memcpy(array, swap, right * sizeof(VAR));
		}
		else
		{
			VAR *pta, *ptb, *ptc, *ptd;

			pta = array;
			ptb = pta + left;

			bridge = left - right;

			if (bridge <= swap_size && bridge > 3)
			{
				ptc = pta + right;
				ptd = ptc + left;

				memcpy(swap, ptc, bridge * sizeof(VAR));

				while (right--)
				{
					*ptc++ = *pta; *pta++ = *ptb++;
				}
				memcpy(ptd - bridge, swap, bridge * sizeof(VAR));
			}
			else
			{
				ptc = ptb;
				ptd = ptc + right;

				bridge = right / 2;

				while (bridge--)
				{
					temp = *--ptb; *ptb = *pta; *pta++ = *ptc; *ptc++ = *--ptd; *ptd = temp;
				}

				bridge = (ptb - pta) / 2;

				while (bridge--)
				{
					temp = *--ptb; *ptb = *pta; *pta++ = *--ptd; *ptd = temp;
				}

				bridge = (ptd - pta) / 2;

				while (bridge--)
				{
					temp = *pta; *pta++ = *--ptd; *ptd = temp;
				}
			}
		}
	}
	else
	{
		VAR *pta, *ptb;

		pta = array;
		ptb = pta + left;

		while (left--)
		{
			temp = *pta; *pta++ = *ptb; *ptb++ = temp;
		}
	}
}

size_t FUNC(monobound_binary_first)(VAR *array, VAR *value, size_t top, CMPFUNC *cmp)
{
	VAR *end;
	size_t mid;

	end = array + top;

	while (top > 1)
	{
		mid = top / 2;

		if (cmp(value, end - mid) <= 0)
		{
			end -= mid;
		}
		top -= mid;
	}

	if (cmp(value, end - 1) <= 0)
	{
		end--;
	}
	return (end - array);
}

void FUNC(rotate_merge_block)(VAR *array, VAR *swap, size_t swap_size, size_t lblock, size_t right, CMPFUNC *cmp)
{
	size_t left, rblock, unbalanced;

	if (cmp(array + lblock - 1, array + lblock) <= 0)
	{
		return;
	}

	rblock = lblock / 2;
	lblock -= rblock;

	left = FUNC(monobound_binary_first)(array + lblock + rblock, array + lblock, right, cmp);

	right -= left;

	// [ lblock ] [ rblock ] [ left ] [ right ]

	if (left)
	{
		if (lblock + left <= swap_size)
		{
			memcpy(swap, array, lblock * sizeof(VAR));
			memcpy(swap + lblock, array + lblock + rblock, left * sizeof(VAR));
			memmove(array + lblock + left, array + lblock, rblock * sizeof(VAR));

			FUNC(cross_merge)(array, swap, lblock, left, cmp);
		}
		else
		{
			FUNC(trinity_rotation)(array + lblock, swap, swap_size, rblock + left, rblock);

			unbalanced = (left * 2 < lblock) | (lblock * 2 < left);

			if (unbalanced && left <= swap_size)
			{
				FUNC(partial_backward_merge)(array, swap, swap_size, lblock + left, lblock, cmp);
			}
			else if (unbalanced && lblock <= swap_size)
			{
				FUNC(partial_forward_merge)(array, swap, swap_size, lblock + left, lblock, cmp);
			}
			else
			{
				FUNC(rotate_merge_block)(array, swap, swap_size, lblock, left, cmp);
			}
		}
	}

	if (right)
	{
		unbalanced = (right * 2 < rblock) | (rblock * 2 < right);

		if ((unbalanced && right <= swap_size) || right + rblock <= swap_size)
		{
			FUNC(partial_backward_merge)(array + lblock + left, swap, swap_size, rblock + right, rblock, cmp);
		}
		else if (unbalanced && rblock <= swap_size)
		{
			FUNC(partial_forward_merge)(array + lblock + left, swap, swap_size, rblock + right, rblock, cmp);
		}
		else
		{
			FUNC(rotate_merge_block)(array + lblock + left, swap, swap_size, rblock, right, cmp);
		}
	}
}

void FUNC(rotate_merge)(VAR *array, VAR *swap, size_t swap_size, size_t nmemb, size_t block, CMPFUNC *cmp)
{
	VAR *pta, *pte;

	pte = array + nmemb;

	if (nmemb <= block * 2 && nmemb - block <= swap_size)
	{
		FUNC(partial_backward_merge)(array, swap, swap_size, nmemb, block, cmp);

		return;
	}

	while (block < nmemb)
	{
		for (pta = array ; pta + block < pte ; pta += block * 2)
		{
			if (pta + block * 2 < pte)
			{
				FUNC(rotate_merge_block)(pta, swap, swap_size, block, block, cmp);

				continue;
			}
			FUNC(rotate_merge_block)(pta, swap, swap_size, block, pte - pta - block, cmp);

			break;
		}
		block *= 2;
	}
}

///////////////////////////////////////////////////////////////////////////////
//┌─────────────────────────────────────────────────────────────────────────┐//
//│    ██████┐ ██┐   ██┐ █████┐ ██████┐ ███████┐ ██████┐ ██████┐ ████████┐  │//
//│   ██┌───██┐██│   ██│██┌──██┐██┌──██┐██┌────┘██┌───██┐██┌──██┐└──██┌──┘  │//
//│   ██│   ██│██│   ██│███████│██│  ██│███████┐██│   ██│██████┌┘   ██│     │//
//│   ██│▄▄ ██│██│   ██│██┌──██│██│  ██│└────██│██│   ██│██┌──██┐   ██│     │//
//│   └██████┌┘└██████┌┘██│  ██│██████┌┘███████│└██████┌┘██│  ██│   ██│     │//
//│    └──▀▀─┘  └─────┘ └─┘  └─┘└─────┘ └──────┘ └─────┘ └─┘  └─┘   └─┘     │//
//└─────────────────────────────────────────────────────────────────────────┘//
///////////////////////////////////////////////////////////////////////////////

#ifndef cmp
// Adaptive merge for comparison based sorts (non-primitive variants only).
//
// Ingest batches normally arrive nearly ordered by timestamp, with equal
// keys in runs of a few records. Clock skew leaves a small fraction of
// records displaced far ahead or behind. Natural runs plus galloping merges
// handle that shape with roughly one comparison per record, where quadsort's
// fixed 32 element blocks pay several for every stray.
//
// A read-only probe scans for natural runs first and records the boundaries.
// It only hands over to the adaptive sort when the shape is clearly worth it:
//   - the number of runs stays well below the random case, and
//   - one run is much longer than the average (a backbone absorbing strays).
// Random input has about 0.413 runs per record, so it trips the run limit
// early and falls back to the regular code path at the cost of a partial
// scan. Uniformly sized runs (max run about the average) also fall back,
// because block merges sort those more cheaply than galloping merges would.
//
// Runs are never reordered: ascending runs are taken as is, strictly
// descending runs are reversed, ties therefore keep input order.

// consecutive wins on one side before a merge switches to galloping

#ifndef QUAD_ADAPTIVE_GALLOP
#define QUAD_ADAPTIVE_GALLOP 7
#endif

// abort the probe once it finds more than nmemb / this many runs, i.e. once
// the runs get denser than roughly one per this many records

#ifndef QUAD_ADAPTIVE_RUN_DIV
#define QUAD_ADAPTIVE_RUN_DIV 96
#endif

#ifndef QUAD_RUN_DEFINED
#define QUAD_RUN_DEFINED
typedef struct { size_t start; size_t len; int desc; } quad_run;
#endif

// first index in [lo, len) whose element is > key (cmp <= 0 means <= key)

static size_t FUNC(gallop_right)(VAR *array, size_t lo, size_t len, VAR *key, CMPFUNC *cmp)
{
	size_t hi = len;

	while (lo < hi)
	{
		size_t mid = lo + (hi - lo) / 2;

		if (cmp(array + mid, key) <= 0)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return lo;
}

// first index in [lo, len) whose element is >= key (cmp < 0 means < key)

static size_t FUNC(gallop_left)(VAR *array, size_t lo, size_t len, VAR *key, CMPFUNC *cmp)
{
	size_t hi = len;

	while (lo < hi)
	{
		size_t mid = lo + (hi - lo) / 2;

		if (cmp(array + mid, key) < 0)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return lo;
}

// stable merge of a[0..la) and b[0..lb) into a, using swap as scratch

static void FUNC(adaptive_merge)(VAR *base, VAR *swap, size_t la, size_t lb, CMPFUNC *cmp)
{
	VAR *a = base;
	VAR *b = base + la;
	size_t i = 0, j = 0, k = 0;
	size_t lwin = 0, rwin = 0;

	while (i < la && j < lb)
	{
		if (cmp(a + i, b + j) <= 0)
		{
			if (lwin < QUAD_ADAPTIVE_GALLOP)
			{
				swap[k++] = a[i++];
				lwin++;
				rwin = 0;
			}
			else
			{
				size_t hi = FUNC(gallop_right)(a, i, la, b + j, cmp);
				size_t count = hi - i;

				memcpy(swap + k, a + i, count * sizeof(VAR));
				i = hi;
				k += count;
				lwin = 0;
				if (i == la) break;

				hi = FUNC(gallop_left)(b, j, lb, a + i, cmp);
				count = hi - j;
				if (count)
				{
					memcpy(swap + k, b + j, count * sizeof(VAR));
					j = hi;
					k += count;
				}
				rwin = 0;
			}
		}
		else
		{
			if (rwin < QUAD_ADAPTIVE_GALLOP)
			{
				swap[k++] = b[j++];
				rwin++;
				lwin = 0;
			}
			else
			{
				size_t hi = FUNC(gallop_left)(b, j, lb, a + i, cmp);
				size_t count = hi - j;

				memcpy(swap + k, b + j, count * sizeof(VAR));
				j = hi;
				k += count;
				rwin = 0;
				if (j == lb) break;

				hi = FUNC(gallop_right)(a, i, la, b + j, cmp);
				count = hi - i;
				if (count)
				{
					memcpy(swap + k, a + i, count * sizeof(VAR));
					i = hi;
					k += count;
				}
				lwin = 0;
			}
		}
	}
	if (i < la)
	{
		memcpy(swap + k, a + i, (la - i) * sizeof(VAR));
	}
	if (j < lb)
	{
		memcpy(swap + k, b + j, (lb - j) * sizeof(VAR));
	}
	memcpy(base, swap, (la + lb) * sizeof(VAR));
}

// Merge runs n and n + 1 on the stack, shift the rest down.

static void FUNC(adaptive_collapse)(VAR *array, VAR *swap, quad_run *runs, size_t *sp, size_t n, CMPFUNC *cmp)
{
	size_t la = runs[n].len, lb = runs[n + 1].len;
	size_t m;

	FUNC(adaptive_merge)(array + runs[n].start, swap, la, lb, cmp);

	runs[n].len = la + lb;
	for (m = n + 1 ; m + 1 < *sp ; m++)
	{
		runs[m] = runs[m + 1];
	}
	(*sp)--;
}

// Read-only probe: find natural runs and record their boundaries in runs[].
// Ascending runs (cmp <= 0) are left alone; strictly descending runs (cmp > 0)
// are recorded and reversed later by the adaptive sort. Returns the number of
// runs found, or 0 when the input is too fragmented, too uniform, or otherwise
// not clearly a small number of runs dominated by one long backbone.
//
// Galloping only pays when a long run absorbs many small runs. Uniform input
// (e.g. many equalsized runs) would cost extra compared to the regular block
// merge, so the probe also returns the longest run and the caller requires
// that it be several times the average run length.

static size_t FUNC(adaptive_probe)(VAR *array, size_t nmemb, quad_run *runs, size_t limit, size_t *longest, CMPFUNC *cmp)
{
	size_t pos = 0, sp = 0, max = 0;

	while (pos < nmemb)
	{
		size_t run;

		if (pos + 1 == nmemb)
		{
			run = 1;
			runs[sp].desc = 0;
		}
		else if (cmp(array + pos, array + pos + 1) <= 0)
		{
			run = 2;
			while (pos + run < nmemb && cmp(array + pos + run - 1, array + pos + run) <= 0)
			{
				run++;
			}
			runs[sp].desc = 0;
		}
		else
		{
			run = 2;
			while (pos + run < nmemb && cmp(array + pos + run - 1, array + pos + run) > 0)
			{
				run++;
			}
			runs[sp].desc = 1;
		}

		if (run > max)
		{
			max = run;
		}

		runs[sp].start = pos;
		runs[sp].len = run;
		sp++;
		pos += run;

		if (sp > limit)
		{
			return 0;
		}

		// Early bail for uniform run structure: uniformly sized runs are not
		// worth adapting and the regular block merge is cheaper. A real
		// backbone keeps the longest run above the average even early on,
		// while uniform runs sit at max/average = 1, so a loose bound suffices.

		if (sp >= 16 && 2 * max < 3 * (pos / sp))
		{
			return 0;
		}
	}
	*longest = max;
	return sp;
}

static int FUNC(adaptive_sort)(VAR *array, size_t nmemb, CMPFUNC *cmp)
{
	VAR *swap;
	quad_run *runs;
	size_t sp, i, limit, max_runs, longest = 0;

	limit = nmemb / QUAD_ADAPTIVE_RUN_DIV + 8;

	// the probe aborts after limit entries, structured input needs one per run

	max_runs = limit + 2;

	runs = (quad_run *) malloc(max_runs * sizeof(quad_run));

	if (runs == NULL)
	{
		return -1;
	}

	sp = FUNC(adaptive_probe)(array, nmemb, runs, limit, &longest, cmp);

	if (sp == 0)
	{
		// too fragmented; regular quadsort will take over

		free(runs);
		return 1;
	}

	// Galloping wins only with an unbalanced run structure: one long backbone
	// absorbing many short runs. Uniform runs (longest about average) merge
	// cheaper with the regular block merge, so fall back for them. A single run
	// is already sorted (or a strictly descending run to reverse) and is kept.

	if (sp > 1 && longest < 3 * (nmemb / sp))
	{
		free(runs);
		return 1;
	}

	swap = (VAR *) malloc(nmemb * sizeof(VAR));

	if (swap == NULL)
	{
		free(runs);
		return -1;
	}

	// reverse strictly descending runs; equal elements never cross because
	// a descending run is strictly descending

	for (i = 0 ; i < sp ; i++)
	{
		size_t start = runs[i].start, len = runs[i].len, j;

		if (runs[i].desc)
		{
			for (j = 0 ; j < len / 2 ; j++)
			{
				VAR t = array[start + j];
				array[start + j] = array[start + len - 1 - j];
				array[start + len - 1 - j] = t;
			}
		}
	}

	// timsort merge collapse: merge while the run sizes violate the balanced
	// growth invariant, then drain the remaining runs top down

	while (sp > 2)
	{
		if (runs[sp - 3].len <= runs[sp - 2].len + runs[sp - 1].len)
		{
			size_t n = (runs[sp - 3].len < runs[sp - 1].len) ? sp - 3 : sp - 2;
			FUNC(adaptive_collapse)(array, swap, runs, &sp, n, cmp);
		}
		else if (runs[sp - 2].len <= runs[sp - 1].len)
		{
			FUNC(adaptive_collapse)(array, swap, runs, &sp, sp - 2, cmp);
		}
		else
		{
			break;
		}
	}

	while (sp > 1)
	{
		FUNC(adaptive_collapse)(array, swap, runs, &sp, sp - 2, cmp);
	}

	free(swap);
	free(runs);
	return 0;
}

#endif

void FUNC(quadsort)(void *array, size_t nmemb, CMPFUNC *cmp)
{
	VAR *pta = (VAR *) array;

	if (nmemb < 32)
	{
		VAR swap[nmemb];

		FUNC(tail_swap)(pta, swap, nmemb, cmp);
		return;
	}

#ifndef cmp
	// comparison based sorts use the adaptive merge; the cmp macro (primitive)
	// variants strictly keep the original quadsort code path

	if (FUNC(adaptive_sort)(pta, nmemb, cmp) == 0)
	{
		return;
	}
#endif
	if (FUNC(quad_swap)(pta, nmemb, cmp) == 0)
	{
		VAR *swap = NULL;
		size_t block, swap_size = nmemb;

		if (nmemb > 4194304) for (swap_size = 4194304 ; swap_size * 8 <= nmemb ; swap_size *= 4) {}

		swap = (VAR *) malloc(swap_size * sizeof(VAR));

		if (swap == NULL)
		{
			VAR stack[512];

			block = FUNC(quad_merge)(pta, stack, 512, nmemb, 32, cmp);

			FUNC(rotate_merge)(pta, stack, 512, nmemb, block, cmp);

			return;
		}
		block = FUNC(quad_merge)(pta, swap, swap_size, nmemb, 32, cmp);

		FUNC(rotate_merge)(pta, swap, swap_size, nmemb, block, cmp);

		free(swap);
	}
}

void FUNC(quadsort_swap)(void *array, void *swap, size_t swap_size, size_t nmemb, CMPFUNC *cmp)
{
	VAR *pta = (VAR *) array;
	VAR *pts = (VAR *) swap;

	if (nmemb <= 96)
	{
		FUNC(tail_swap)(pta, pts, nmemb, cmp);
	}
	else if (FUNC(quad_swap)(pta, nmemb, cmp) == 0)
	{
		size_t block = FUNC(quad_merge)(pta, pts, swap_size, nmemb, 32, cmp);

		FUNC(rotate_merge)(pta, pts, swap_size, nmemb, block, cmp);
	}
}
