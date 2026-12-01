#pragma once

#ifndef __FILELOADER_H__
#define __FILELOADER_H__

#include "GlobalConstants.h"
#include "FileDoesNotExistException.h"

#include <cstdio>
#include <string>
#include <vector>
#include <memory>

class FileSearchPathCollection;

class FileLoader
{
public:
  FileLoader() JVMX_NOEXCEPT;
  explicit FileLoader(const std::string& searchPathsKey) JVMX_NOEXCEPT;
  explicit FileLoader(std::shared_ptr<FileSearchPathCollection> pSearchPaths) JVMX_NOEXCEPT;

  virtual ~FileLoader() JVMX_NOEXCEPT;

  virtual bool IsOpen() const;

  virtual void Close();

  virtual const char *GetFileName() const;

  virtual void Open( const JVMX_CHAR_TYPE * pFileName );

  virtual long GetFileSize() const;

  virtual void ReadBytes( uint8_t *pBuffer, size_t length );

  virtual void AddSearchPath( const JVMX_CHAR_TYPE *pPath );
  virtual void AddSearchPath(const JavaString& path);

  virtual void SetSearchPathsKey(const std::string& key);

private:
  FileLoader( FileLoader &other );

  FileLoader &operator=(FileLoader &other) const;

protected:
  std::shared_ptr<FileSearchPathCollection> GetSearchPathCollection();

  FILE *m_pFile;
  std::string m_FileName;
  std::string m_SearchPathsKey;
  std::shared_ptr<FileSearchPathCollection> m_pSearchPaths;
};

#endif // __IFILELOADER_H__
