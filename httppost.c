/////////////////////////////////////////////////////////////////////////////
//
// http.c
//
// MiniWeb HTTP POST implementation for 
// Copyright (c) 2005-2011 Stanley Huang <stanleyhuangyc@gmail.com>
//
/////////////////////////////////////////////////////////////////////////////
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "httppil.h"
#include "httpapi.h"
#include "httpint.h"

////////////////////////////////////////////////////////////////////////////
// _mwFindMultipartBoundary
// Searches a memory buffer for a multi-part boundary string
////////////////////////////////////////////////////////////////////////////
char* _mwFindMultipartBoundary(char *poHaystack, int iHaystackSize, char *poNeedle)
{
  int i;
  int iNeedleLength = (int)strlen(poNeedle);
  
//  ASSERT(iNeedleLength > 0);
  for (i=0; i <= (iHaystackSize-iNeedleLength-2); i++){
    if (*(poHaystack+i)==0x0d && *(poHaystack+i+1)==0x0a &&
        memcmp(poHaystack+i+2, poNeedle, iNeedleLength) == 0) {
      return (poHaystack+i);
    }
  }
  
  return NULL;
}

////////////////////////////////////////////////////////////////////////////
// mwFileUploadRegister
// Register a MULTIPART FILE UPLOAD callback
////////////////////////////////////////////////////////////////////////////
PFNFILEUPLOADCALLBACK mwFileUploadRegister(HttpParam *httpParam, PFNFILEUPLOADCALLBACK pfnUploadCb) 
{
  PFNFILEUPLOADCALLBACK pfnUploadPrevCb=httpParam->pfnFileUpload;
  
  // save new CB
  if (pfnUploadCb==NULL) return NULL;
  httpParam->pfnFileUpload=pfnUploadCb;
  
  // return previous CB (so app can chain onto it)
  return pfnUploadPrevCb;
}

////////////////////////////////////////////////////////////////////////////
// mwPostRegister
// Register a POST callback
////////////////////////////////////////////////////////////////////////////
PFNPOSTCALLBACK mwPostRegister(HttpParam *httpParam, PFNPOSTCALLBACK pfnPostCb) 
{
  PFNPOSTCALLBACK pfnPostPrevCb=httpParam->pfnPost;

  // save new CB
  if (pfnPostCb==NULL) return NULL;
  httpParam->pfnPost=pfnPostCb;

  // return previous CB (so app can chain onto it)
  return pfnPostPrevCb;
}

////////////////////////////////////////////////////////////////////////////
// _mwNotifyPostVars
// Process posted variables and do callback with parameter list
////////////////////////////////////////////////////////////////////////////
void _mwNotifyPostVars(HttpParam *hp, HttpSocket* phsSocket, PostParam *pp)
{
  // if found any vars
  if (pp->iNumParams>0 && hp->pfnPost) {
    int iReturn;
    
    // call app callback to process post vars
	iReturn=(hp->pfnPost)(pp);
    
    switch(iReturn) {
    case WEBPOST_AUTHENTICATIONON:
      DBG("Http authentication on\n");
	  SETFLAG(phsSocket,FLAG_AUTHENTICATION)
      break;
    case WEBPOST_AUTHENTICATIONOFF:
      DBG("Http authentication off\n");
	  CLRFLAG(phsSocket,FLAG_AUTHENTICATION)
      break;
    case WEBPOST_AUTHENTICATED:
      {
		/*
        struct sockaddr_in sinAddress;
        socklen_t sLength=sizeof(struct sockaddr_in);
        getpeername(phsSocket->socket,
                    (struct sockaddr*)&sinAddress,&sLength);
        
        hp->dwAuthenticatedNode=ntohl(sinAddress.sin_addr.s_addr);
		*/
		hp->dwAuthenticatedNode = phsSocket->ipAddr.laddr;
		SYSLOG(LOG_INFO,"[%d] Http authenticated\n", phsSocket->socket);
        
        // Set authentication period
        hp->tmAuthExpireTime = time(NULL) + HTTPAUTHTIMEOUT;
      }
      break;
    case WEBPOST_NOTAUTHENTICATED:
	  SYSLOG(LOG_INFO,"[%d] Http authentication failed\n", phsSocket->socket);
      hp->dwAuthenticatedNode=0;
      break;
    }
  }
  

  // was a redirect filename returned
  if (strlen(pp->pchPath) == 0) {
    // redirect to index page
    _mwRedirect(phsSocket, "/");
  }
}

////////////////////////////////////////////////////////////////////////////
// _mwProcessMultipartPost
// Streaming multipart/form-data parser.
// Data already in phsSocket->buffer (writeLocation bytes) is parsed; when
// fNoRecv is FALSE, more data is read from the socket first.
// File parts are passed to hp->pfnFileUpload chunk by chunk:
//   HTTPUPLOAD_FIRSTCHUNK (0 bytes, filename known) -> open
//   HTTPUPLOAD_MORECHUNKS (n bytes)                  -> write
//   HTTPUPLOAD_LASTCHUNK  (n bytes, may be 0)        -> write + close
// Returns 1 when the whole body was parsed, 0 when more data is needed,
// -1 on error (connection will be closed, callback cleans up).
////////////////////////////////////////////////////////////////////////////
enum {
	MP_PREAMBLE = 0,
	MP_AFTER_BOUNDARY,
	MP_HEADERS,
	MP_DATA,
	MP_DONE
};

static char* _mwMemFind(char* hay, size_t hayLen, const char* needle, size_t needleLen)
{
	size_t i;
	if (needleLen == 0 || hayLen < needleLen) return NULL;
	for (i = 0; i + needleLen <= hayLen; i++) {
		if (hay[i] == needle[0] && !memcmp(hay + i, needle, needleLen))
			return hay + i;
	}
	return NULL;
}

// extract value of attribute (e.g. name="xxx") from a header line
static int _mwGetHeaderAttr(const char* line, const char* attr, char* out, size_t outSize)
{
	const char* p = line;
	size_t attrLen = strlen(attr);
	size_t n = 0;
	out[0] = 0;
	while ((p = _mwStrStrNoCase((char*)p, (char*)attr)) != NULL) {
		// must be at start of a token (avoid "filename=" matching "name=")
		if (p == line || p[-1] == ' ' || p[-1] == ';' || p[-1] == '\t') break;
		p += attrLen;
	}
	if (!p) return -1;
	p += attrLen;
	if (*p == '"') {
		p++;
		while (*p && *p != '"' && *p != '\r' && *p != '\n' && n < outSize - 1) out[n++] = *(p++);
	} else {
		while (*p && *p != ';' && *p != '\r' && *p != '\n' && n < outSize - 1) out[n++] = *(p++);
	}
	out[n] = 0;
	return (int)n;
}

static void _mwMultipartAddParam(HttpMultipart* pxMP, const char* name, const char* value, size_t valueLen)
{
	if (pxMP->pp.iNumParams >= MAXPOSTPARAMS) return;
	pxMP->pp.stParams[pxMP->pp.iNumParams].pchParamName = strdup(name);
	pxMP->pp.stParams[pxMP->pp.iNumParams].pchParamValue = calloc(valueLen + 1, 1);
	memcpy(pxMP->pp.stParams[pxMP->pp.iNumParams].pchParamValue, value, valueLen);
	DBG("Http multipart POST var %d [%s]=[%s]\n", pxMP->pp.iNumParams, name,
		pxMP->pp.stParams[pxMP->pp.iNumParams].pchParamValue);
	pxMP->pp.iNumParams++;
}

// hand a piece of part data to the file callback or the field buffer
static int _mwMultipartEmit(HttpParam *httpParam, HttpMultipart* pxMP, char* data, size_t len, int last)
{
	if (pxMP->fIsFile) {
		if (len == 0 && !last) return 0;
		pxMP->oFileuploadStatus = last ? HTTPUPLOAD_LASTCHUNK : HTTPUPLOAD_MORECHUNKS;
		if (httpParam->pfnFileUpload && (httpParam->pfnFileUpload)(pxMP, (OCTET*)data, len))
			return -1;
		if (last) {
			httpParam->stats.fileUploadCount++;
			_mwMultipartAddParam(pxMP, pxMP->pchFieldName, pxMP->pchFilename, strlen(pxMP->pchFilename));
		}
	} else {
		size_t room = sizeof(pxMP->pchFieldValue) - 1 - pxMP->fieldValueLen;
		if (len > room) len = room;
		memcpy(pxMP->pchFieldValue + pxMP->fieldValueLen, data, len);
		pxMP->fieldValueLen += len;
		if (last) {
			_mwMultipartAddParam(pxMP, pxMP->pchFieldName, pxMP->pchFieldValue, pxMP->fieldValueLen);
		}
	}
	return 0;
}

int _mwProcessMultipartPost(HttpParam *httpParam, HttpSocket* phsSocket, BOOL fNoRecv)
{
	HttpMultipart *pxMP = phsSocket->pxMP;
	char *buf = phsSocket->buffer;
	const size_t cap = HTTPMAXRECVBUFFER - 1;
	size_t blen;
	char delim[sizeof(pxMP->pchBoundaryValue) + 2];

	if (pxMP == NULL || !pxMP->pchBoundaryValue[0]) {
		return -1;
	}
	blen = strlen(pxMP->pchBoundaryValue);
	delim[0] = '\r';
	delim[1] = '\n';
	memcpy(delim + 2, pxMP->pchBoundaryValue, blen + 1);

	// Grab more POST data from the socket
	if (!fNoRecv) {
		int sLength;
		if (pxMP->writeLocation >= cap) return -1;
		sLength = recv(phsSocket->socket, buf + pxMP->writeLocation, (int)(cap - pxMP->writeLocation), 0);
		if (sLength <= 0) {
			DBG("Socket closed by peer during multipart upload\n");
			return -1;
		}
		pxMP->writeLocation += sLength;
		pxMP->bytesReceived += sLength;
#ifndef WINCE
		phsSocket->tmExpirationTime = time(NULL) + httpParam->tmSocketExpireTime;
#else
		phsSocket->tmExpirationTime = GetTickCount() + httpParam->tmSocketExpireTime;
#endif
	}

	for (;;) {
		size_t avail = pxMP->writeLocation;
		size_t consumed = 0;
		char *p;

		switch (pxMP->iState) {
		case MP_PREAMBLE:
			p = _mwMemFind(buf, avail, pxMP->pchBoundaryValue, blen);
			if (p) {
				consumed = (p - buf) + blen;
				pxMP->iState = MP_AFTER_BOUNDARY;
			} else if (avail > blen) {
				consumed = avail - blen;	// discard preamble, keep possible partial boundary
			}
			break;
		case MP_AFTER_BOUNDARY:
			if (avail < 2) break;
			if (buf[0] == '-' && buf[1] == '-') {
				pxMP->iState = MP_DONE;
				consumed = avail;
			} else if (buf[0] == '\r' && buf[1] == '\n') {
				pxMP->iState = MP_HEADERS;
				consumed = 2;
			} else {
				DBG("Malformed multipart boundary\n");
				return -1;
			}
			break;
		case MP_HEADERS:
			p = _mwMemFind(buf, avail, HTTP_HEADER_END, 4);
			if (!p) {
				if (avail >= cap) return -1;	// part header too large
				break;
			} else {
				char hdr[2048];
				size_t hlen = p - buf;
				char *cd;
				if (hlen >= sizeof(hdr)) hlen = sizeof(hdr) - 1;
				memcpy(hdr, buf, hlen);
				hdr[hlen] = 0;
				pxMP->pchFieldName[0] = 0;
				pxMP->pchFilename[0] = 0;
				pxMP->fIsFile = 0;
				pxMP->fieldValueLen = 0;
				cd = _mwStrStrNoCase(hdr, "Content-Disposition:");
				if (cd) {
					_mwGetHeaderAttr(cd, "name=", pxMP->pchFieldName, sizeof(pxMP->pchFieldName));
					if (_mwGetHeaderAttr(cd, "filename=", pxMP->pchFilename, sizeof(pxMP->pchFilename)) >= 0) {
						pxMP->fIsFile = 1;
					}
				}
				consumed = (p - buf) + 4;
				pxMP->iState = MP_DATA;
				if (pxMP->fIsFile && !pxMP->pchFilename[0]) {
					// file input left empty: ignore the (empty) part
					pxMP->fIsFile = 0;
				} else if (pxMP->fIsFile) {
					DBG("Multipart file upload: %s\n", pxMP->pchFilename);
					pxMP->oFileuploadStatus = HTTPUPLOAD_FIRSTCHUNK;
					if (httpParam->pfnFileUpload && (httpParam->pfnFileUpload)(pxMP, (OCTET*)buf, 0))
						return -1;
				}
			}
			break;
		case MP_DATA:
			p = _mwMemFind(buf, avail, delim, blen + 2);
			if (p) {
				if (_mwMultipartEmit(httpParam, pxMP, buf, p - buf, 1)) return -1;
				consumed = (p - buf) + blen + 2;
				pxMP->iState = MP_AFTER_BOUNDARY;
			} else if (avail > blen + 1) {
				// everything except a possible partial delimiter at the end
				size_t safe = avail - (blen + 1);
				if (_mwMultipartEmit(httpParam, pxMP, buf, safe, 0)) return -1;
				consumed = safe;
			}
			break;
		case MP_DONE:
			pxMP->writeLocation = 0;
			_mwNotifyPostVars(httpParam, phsSocket, &(pxMP->pp));
			DBG("Multipart POST on socket %d complete!\n", phsSocket->socket);
			return 1;
		}

		if (consumed == 0) break;	// need more data
		memmove(buf, buf + consumed, avail - consumed);
		pxMP->writeLocation -= consumed;
	}

	if (pxMP->bytesTotal && pxMP->bytesReceived >= pxMP->bytesTotal) {
		// all the body arrived but no closing boundary was found
		DBG("Multipart POST truncated or malformed\n");
		return -1;
	}
	return 0;
} // end of _mwProcessMultipartPost

////////////////////////////////////////////////////////////////////////////
// _mwProcessPostVars
// Extract and process POST variables
// NOTE: the function damages the recvd data
////////////////////////////////////////////////////////////////////////////
void _mwProcessPostVars(HttpParam *httpParam, HttpSocket* phsSocket,
                          int iContentOffset,
                          int contentLength)
{
  BOOL bAuthenticated;
  
  bAuthenticated=_mwCheckAuthentication(httpParam, phsSocket);
  //ASSERT(iContentOffset+contentLength<=phsSocket->dataLength);

  // extract the posted vars
  if (httpParam->pfnPost!=NULL) {
    int i;
    char* pchPos;
    char* pchVar=phsSocket->buffer+iContentOffset;
    PostParam pp;
    
    // init number of param block
    memset(&pp, 0, sizeof(PostParam));
	pp.httpParam = httpParam;
    
    // null terminate content data
    *(pchVar+contentLength)='\0';
    
    // process each param
    for (i=0;i<MAXPOSTPARAMS;i++) {
      // find =
      pchPos=strchr(pchVar,'=');
      if (pchPos==NULL) {
        break;
      }
      // terminate var name and add to parm list
      *pchPos='\0'; 
      pp.stParams[pp.iNumParams].pchParamName=pchVar;
      
      // terminate var value and add to parm list
      pp.stParams[pp.iNumParams].pchParamValue=pchPos+1;
      pchPos=strchr(pchPos+1,'&');
      if (pchPos!=NULL) {
        *pchPos='\0'; // null term current value
      }
      
      // if not authenticated then only process vars starting with .
      if (bAuthenticated || 
          (*pp.stParams[pp.iNumParams].pchParamName=='.')) {
        // convert any encoded characters
        mwDecodeString(pp.stParams[pp.iNumParams].pchParamValue);
        
        DBG("Http POST var %d [%s]=[%s]\n",
               pp.iNumParams,
               pp.stParams[pp.iNumParams].pchParamName,
               pp.stParams[pp.iNumParams].pchParamValue);
        
        pp.iNumParams++;
      } else {
        DBG("Http POST var [%s]=[%s] skipped - not authenticated\n",
               pp.stParams[pp.iNumParams].pchParamName,
               pp.stParams[pp.iNumParams].pchParamValue);
      }
      
      // if last var then quit
      if (pchPos==NULL) {
        break;
      }
      
      // move to next var
      pchVar=pchPos+1;
    }

    // process and callback with list of vars
    _mwNotifyPostVars(httpParam, phsSocket, &pp);

  } else {
    // redirect to index page
    _mwRedirect(phsSocket, "/");
  }
} // end of _mwProcessPostVars

////////////////////////////////////////////////////////////////////////////
// _mwProcessPost
// Process a POST request 
////////////////////////////////////////////////////////////////////////////
void _mwProcessPost(HttpParam* httpParam, HttpSocket* phsSocket)
{
  int contentLength=-1;
  int iHeaderLength=0;
  
  //ASSERT(phsSocket->buffer!=NULL);
  
  // null terminate the buffer
  *(phsSocket->buffer+phsSocket->dataLength)=0;
  
  // find content length
  {
    char* pchContentLength;
    
    pchContentLength=strstr(phsSocket->buffer,
                                       HTTP_CONTENTLENGTH);
    if (pchContentLength!=NULL) {
      pchContentLength+=strlen(HTTP_CONTENTLENGTH);
      contentLength=atoi(pchContentLength);
    }
  }
  
  // check if content length found
  if (contentLength>0) {
    
    // check if this is a multipart POST
    if ((HttpMultipart*)phsSocket->ptr == NULL) {
      char *pchMultiPart = _mwStrStrNoCase(phsSocket->buffer, 
                                             HTTP_MULTIPARTHEADER);
      
      if (pchMultiPart != NULL) {
        // We need the full HTTP header before processing (ends in '\r\n\r\n')
        char *pchHttpHeaderEnd = strstr(phsSocket->buffer, HTTP_HEADER_END);
        
        if (pchHttpHeaderEnd != NULL) {
          char *pchBoundarySearch = NULL;
          int iHttpHeaderLength = (int)(pchHttpHeaderEnd + 2 - phsSocket->buffer);
          
          DBG("Http multipart POST received on socket %d\n",
                 phsSocket->socket);
          
          // Allocate multipart structure information for socket
          phsSocket->ptr = calloc(1,sizeof(HttpMultipart));
          //ASSERT((HttpMultipart*)phsSocket->ptr != NULL);
          
          // What is the 'boundary' value
          strcpy(((HttpMultipart*)phsSocket->ptr)->pchBoundaryValue,"--");
          pchBoundarySearch = _mwStrStrNoCase(phsSocket->buffer, 
                                                HTTP_MULTIPARTBOUNDARY);
          if (pchBoundarySearch != NULL) {
            sscanf(pchBoundarySearch+9,"%s",
                   ((HttpMultipart*)phsSocket->ptr)->pchBoundaryValue+2);
          } else {
            DBG("Error! Http multipart POST header recvd on socket %d does not contain a boundary value\n",
                   phsSocket->socket);
            SETFLAG(phsSocket, FLAG_CONN_CLOSE);
            return;
          }
          
          //ASSERT(phsSocket->buffer != NULL);
          
          // Shift window to start at first boundary indicator
          ((HttpMultipart*)phsSocket->ptr)->writeLocation = 
            phsSocket->dataLength - iHttpHeaderLength;
          //ASSERT(((HttpMultipart*)phsSocket->ptr)->writeLocation >= 0);
          memmove(phsSocket->buffer, pchHttpHeaderEnd + 2, 
                  ((HttpMultipart*)phsSocket->ptr)->writeLocation);
          memset(phsSocket->buffer + ((HttpMultipart*)phsSocket->ptr)->writeLocation, 0,
                HTTPMAXRECVBUFFER - ((HttpMultipart*)phsSocket->ptr)->writeLocation);
        } 
        else {
          DBG("Http multipart POST on socket %d waiting for additional header info\n",
                       phsSocket->socket);
        }
        
        return;
      }
    }
    
    // it's a normal POST. find body of message
    {
      int iLineLength;
      
      do {
        iLineLength=(int)strcspn(phsSocket->buffer+iHeaderLength,"\r\n");
        iHeaderLength+=(iLineLength+2); // move to next line
      } while (iLineLength>0 && iHeaderLength<=phsSocket->dataLength);
    }
    
    // check if we have the whole message
    if (iHeaderLength+contentLength <= phsSocket->dataLength) {
      // process the variables
      _mwProcessPostVars(httpParam, phsSocket,iHeaderLength,contentLength);
    } else {
      // not enough content received yet
      DBG("Http POST on socket %d waiting for additional data (%d of %d recvd)\n",
                   phsSocket->socket,phsSocket->dataLength-iHeaderLength,
                   contentLength);
    }
  } else {
    #if 0
    // header does not contain content length
    SYSLOG(LOG_ERR,"Error! Http POST header recvd on socket %d does not contain content length\n",
           phsSocket->socket);
    #endif
   
  }
} // end of _mwProcessPost
