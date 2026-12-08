//
// Minimal HTTP/language/password glue for the IPP-only build of libcups.
//
// The IPP-only build compiles the IPP message code without the HTTP, TLS,
// DNS-SD, and localization layers.  The functions here provide the small
// subset of those layers that the IPP code references.  Reading or writing
// IPP messages over an http_t connection is not available in this build; use
// ippReadIO/ippWriteIO or ippReadFile/ippWriteFile instead.
//
// Copyright © 2021-2026 by OpenPrinting.
//
// Licensed under Apache License v2.0.  See the file "LICENSE" for more
// information.
//

#include "cups-private.h"


struct _cups_lang_s			// Minimal language data
{
  char	language[16];			// Language name
};

static cups_lang_t	ipp_lang = { "en" };


cups_lang_t *
cupsLangDefault(void)
{
  return (&ipp_lang);
}


const char *
cupsLangGetName(cups_lang_t *lang)
{
  return (lang ? lang->language : "en");
}


const char *
cupsLangGetString(cups_lang_t *lang,
                  const char  *message)
{
  (void)lang;

  return (message);
}


void
_cupsSetError(ipp_status_t status,
              const char   *message,
	      bool         localize)
{
  _cups_globals_t	*cg = _cupsGlobals();


  (void)localize;

  if (!message && errno)
    message = strerror(errno);

  cg->last_error = status;

  if (cg->last_status_message)
  {
    _cupsStrFree(cg->last_status_message);
    cg->last_status_message = NULL;
  }

  if (message)
    cg->last_status_message = _cupsStrAlloc(message);
}


void
_cupsSetDefaults(void)
{
}


const char *
_cupsGetPassword(const char *prompt)
{
  (void)prompt;

  return (NULL);
}


void
_httpFreeCredentials(_http_tls_credentials_t *credentials)
{
  (void)credentials;
}


void
httpClose(http_t *http)
{
  (void)http;
}


bool
cupsFileClose(cups_file_t *fp)
{
  (void)fp;

  return (true);
}


ssize_t
httpRead(http_t *http,
         char   *buffer,
	 size_t length)
{
  (void)http; (void)buffer; (void)length;

  errno = ENOTSUP;
  return (-1);
}


ssize_t
httpWrite(http_t     *http,
          const char *buffer,
	  size_t     length)
{
  (void)http; (void)buffer; (void)length;

  errno = ENOTSUP;
  return (-1);
}


bool
httpWait(http_t *http,
         int    msec)
{
  (void)http; (void)msec;

  return (false);
}


http_uri_status_t
httpSeparateURI(http_uri_coding_t decoding,
                const char        *uri,
		char              *scheme,
		size_t            schemelen,
		char              *username,
		size_t            usernamelen,
		char              *host,
		size_t            hostlen,
		int               *port,
		char              *resource,
		size_t            resourcelen)
{
  const char	*ptr;			// Pointer into URI


  (void)decoding;

  if (!uri || !scheme || !username || !host || !port || !resource)
    return (HTTP_URI_STATUS_BAD_ARGUMENTS);

  *scheme = *username = *host = *resource = '\0';
  *port   = 0;

  if ((ptr = strchr(uri, ':')) == NULL || ptr == uri)
    return (HTTP_URI_STATUS_MISSING_SCHEME);

  cupsCopyString(scheme, uri, (size_t)(ptr - uri + 1) < schemelen ? (size_t)(ptr - uri + 1) : schemelen);
  cupsCopyString(resource, ptr + 1, resourcelen);
  (void)usernamelen; (void)hostlen;

  return (HTTP_URI_STATUS_OK);
}


const char *
httpURIStatusString(http_uri_status_t status)
{
  return (status == HTTP_URI_STATUS_OK ? "OK" : "Bad URI");
}
