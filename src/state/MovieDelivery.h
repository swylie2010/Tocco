#pragma once
/* F77 private output transaction seam. The normal service supplies the bundled
   worker; qualification supplies a distinct failure executable. */
#include "MovieService.h"
namespace MusiqueBox::MovieDetail {
MovieResult deliver(const MovieReference& movie,juce::var request,const std::string& destination,
    const std::function<bool()>& cancelled,const juce::File& workerExecutable={},int timeoutMs=300000);
}
