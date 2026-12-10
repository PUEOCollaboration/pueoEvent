/****************************************************************************************
*   Dataset.cc            The implementation of pueo::Dataset
*  
*   This file is used for convenient access to PUEO data. Adapted from AnitaDatast. 
* 
*  Cosmin Deaconu <cozzyd@kicp.uchicago.edu>    
*  Ben Strutt <strutt@physics.ucla.edu> 
*
*
*  (C) 2023-, The Payload for Ultrahigh Energy Observations (PUEO) Collaboration
* 
*  This file is part of pueoEvent, the ROOT I/O library for PUEO. 
* 
*  pueoEvent is free software: you can redistribute it and/or modify it under the
*  terms of the GNU General Public License as published by the Free Software
*  Foundation, either version 2 of the License, or (at your option) any later
*  version.
* 
*  Foobar is distributed in the hope that it will be useful, but WITHOUT ANY
*  WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR
*  A PARTICULAR PURPOSE. See the GNU General Public License for more details.
* 
*  You should have received a copy of the GNU General Public License along with
*  Foobar. If not, see <https://www.gnu.org/licenses/
*
****************************************************************************************/ 






#include "pueo/Dataset.h"
#include "pueo/UsefulEvent.h"
#include "pueo/RawHeader.h"
#include "pueo/DaqHsk.h"
#include "pueo/Nav.h"
#include "pueo/TruthEvent.h" 
#include "pueo/Version.h" 
#include "pueo/Conventions.h"

#include "TTreeIndex.h" 
#include <math.h>
#include "TFile.h" 
#include "TTree.h" 
#include <stdlib.h>
#include <unistd.h>
#include "TMath.h"
#include "TPluginManager.h"
#include "TROOT.h"
#include "TEventList.h" 
#include "TCut.h" 
#include "TMutex.h" 
#include <dirent.h>
#include <algorithm>
#include "TEnv.h" 
#include <iostream>
#include <fstream>
#include <sstream>



static TFile* fHiCalGpsFile[2];
static TTree* fHiCalGpsTree[2];
static Double_t fHiCalLon[2];
static Double_t fHiCalLat[2];
static Double_t fHiCalAlt[2];
static Int_t fHiCalUnixTime[2];




static bool verbose = false;

void pueo::Dataset::setVerboseOutput(bool v) { verbose = v; }


static TFile * openIfAnyExist(int num, ...)
{

  va_list args; 
  va_start(args, num); 

  for (int i = 0; i < num; i++) 
  {
    const char * f = va_arg(args, const char *); 

    int olderr = gErrorIgnoreLevel;
    if (!verbose) gErrorIgnoreLevel = kFatal;
    TFile * opened = TFile::Open(f);
    gErrorIgnoreLevel = olderr;
    
    if (opened)
    {
      return opened; 
    }
  }

  va_end(args); 

  return 0; 
}
static TFile * openIfExists(const char * file)
{
  return openIfAnyExist(1, file);
}



static const char  pueo_root_data_dir_env[]  = "PUEO_ROOT_DATA"; 
static const char  pueo_versioned_root_data_dir_env[]  = "PUEO%d_ROOT_DATA"; 
static const char  mc_root_data_dir[] = "PUEO_MC_DATA"; 

const char * pueo::Dataset::getDataDir(DataDirectory dir) 
{
  int version = (int) dir; 

  //if anita version number is defined in argument
  if (version > 0) 
  {

    char env_string[sizeof(pueo_versioned_root_data_dir_env)+20]; 
    sprintf(env_string,pueo_versioned_root_data_dir_env, version); 
    const char * tryme = getenv(env_string); 
    if (!tryme)
    {
      fprintf(stderr,"%s, not defined, will try %s\n",env_string, pueo_root_data_dir_env); 
    }
    else return tryme; 
  }
  
  //if monte carlo
  if (version == 0) 
  {
    const char * tryme = getenv(mc_root_data_dir); 
    if (!tryme)
    {
      fprintf(stderr,"%s, not defined, will try %s\n",mc_root_data_dir, pueo_root_data_dir_env); 
    }
    else return tryme; 
  }

  //if version argument is default (-1)
  //if PUEO_ROOT_DATA exists return that, otherwise return what AnitaVersion thinks it should be
  if (const char * tryme = getenv(pueo_root_data_dir_env))
  {
    return tryme; 
  }
  else
  {
    char env_string[sizeof(pueo_versioned_root_data_dir_env)+20]; 
    sprintf(env_string,pueo_versioned_root_data_dir_env, version::get());
    if (const char *tryme = getenv(env_string)) {
      return tryme;
    }
    else {
      fprintf(stderr,"%s, not defined, please define it!", pueo_root_data_dir_env); 
      return 0;
    }
  }

  
}


pueo::Dataset::Dataset(int run,  DataDirectory version, bool decimated, BlindingStrategy strategy)
  : 
  fHeadTree(0), fHeader(0), 
  fEventTree(0), fRawEvent(0), fUsefulEvent(0), 
  fGpsTree(0), fGps(0), 
  fDaqHskTree(0),fDaqH(0),
  fTruthTree(0), fTruth(0), 
  fCutList(0), fRandy()
{
  fHaveUsefulFile = false;
  setStrategy(strategy); 
  currRun = run;
  loadRun(run, version, decimated); 
  loadedBlindTrees = false;
  zeroBlindPointers();
  loadBlindTrees(); // want this to come after opening the data files to try to have correct ANITA flight
}

void  pueo::Dataset::unloadRun() 
{

  for (unsigned i = 0; i < filesToClose.size(); i++) 
  {
    if (verbose) std::cout << "Closing " << filesToClose[i]->GetName() << std::endl;
    delete filesToClose[i]; 
  }

  fHeadTree = 0; 
  fDecimatedHeadTree = 0; 
  fEventTree = 0; 
  fGpsTree = 0; 
  fRunLoaded = false;
  filesToClose.clear();

  if (fCutList) 
  {
    delete fCutList; 
    fCutList = 0; 
  }  

}


pueo::nav::Attitude * pueo::Dataset::gps(bool force_load)
{

  if (fHaveGpsEvent)
  {
    if (fGpsTree->GetReadEntry() != fWantedEntry || force_load) 
    {
      fGpsTree->GetEntry(fWantedEntry);
    }
  }
  else
  {
    if (fGpsDirty || force_load)
    {
      //try one that matches realtime
      //TODO use the correct values once they're available
      int gpsEntry = fGpsTree->GetEntryNumberWithBestIndex(header()->corrected_trigger_time.GetSec(), header()->corrected_trigger_time.GetNanoSec());
      if (gpsEntry == -1)
      {
        gpsEntry = fGpsTree->GetEntryNumberWithBestIndex(header()->triggerTime);
      }
      fGpsTree->GetEntry(gpsEntry);
      fGpsDirty = false;
    }
  }

  return fGps;
}

// Keth's daq hsk playground for Scrandis
pueo::daqhsk::DaqHsk * pueo::Dataset::daqhsk(bool force_load)
{

  if (fHaveDaqHskEvent) // something else?
  {
    if (fDaqHskTree->GetReadEntry() != fWantedEntry || force_load) 
    {
      fDaqHskTree->GetEntry(fWantedEntry);
    }
  }
  else
  {
    if (fGpsDirty || force_load) // what is dirty and havegpsevent
    {
      //try one that matches realtime
      //TODO use the correct values once they're available
      int trigSec = header()->corrected_trigger_time.GetSec();
      int trigNsec = header()->corrected_trigger_time.GetNanoSec();
      if (!fDaqHskTree || !fDaqHskTree->GetTreeIndex()) {
        fprintf(stderr, "  WARNING: daqhsk tree or index is null, returning stale data\n");
        return fDaqH;
      }
      int daqhEntry = fDaqHskTree->GetEntryNumberWithBestIndex(trigSec, trigNsec);
      if (daqhEntry < 0) {
        fprintf(stderr, "  WARNING: no daqhsk entry found for time %d.%09d, returning stale data\n", trigSec, trigNsec);
        return fDaqH;
      }
      fDaqHskTree->GetEntry(daqhEntry);
      fGpsDirty = false;
    }
  }

  return fDaqH;
}


// This function returns a UInt_t representing the lower 24 bits of the L2 mask, but with the logic inverted: a 1 means the phi sector was NOT excluded (it is enabled), and a 0 means it was excluded (masked out due to high trigger rate) and waveforms from channels participating in those L2s should be neglected during analysis like map recon.
UInt_t pueo::Dataset::gimmePhisExlcudeBits(){
  UInt_t theOrigL2Mask = daqhsk()->l2_enable_mask;
  return 0x00FFFFFF & (~theOrigL2Mask);
}

// this function returns false if you send it values out of the bounds or if the 
bool pueo::Dataset::IsL2PhiMasked(int whichPhi, int whichPol, bool override_test,UInt_t test){
  if(whichPhi>11 || whichPhi<0) return false;
  if(whichPol!=0 && whichPol!=1) return false;
  int bit_position = (whichPol*12) + whichPhi;
  if(!override_test){
    UInt_t thisphiexclude = gimmePhisExlcudeBits();
    return ( (UInt_t) (thisphiexclude) >> bit_position) & 1;
  }
  else return ( (UInt_t) (test) >> bit_position) & 1;
}
/**
 * Wrapper function that accepts a wide phi sector (1-24) and maps it 
 * to the underlying overlapping bit mask structure.
 */
bool pueo::Dataset::IsThisPhiPolExcluded(int whichPhi, int whichPol,bool override_test,UInt_t test) {
    if (whichPhi < 1 || whichPhi > 24 || whichPol<0 || whichPol>1) {
      return false;
    }
    int bit_a = phi_to_bits[whichPhi][0];
    int bit_b = phi_to_bits[whichPhi][1];
    bool match_a = IsL2PhiMasked(bit_a,whichPol, override_test,test);
    bool match_b = IsL2PhiMasked(bit_b,whichPol, override_test,test);
    return match_a || match_b;
}



pueo::RawHeader * pueo::Dataset::header(bool force_load) 
{
  if (fDecimated)
  {
    if (force_load)
    {
      fDecimatedHeadTree->GetEntry(fDecimatedEntry); 
    }
  }
  else if ((fHeadTree->GetReadEntry() != fWantedEntry || force_load)) 
  {
    fHeadTree->GetEntry(fWantedEntry); 
  }



  if(theStrat & kInsertedVPolEvents){
    Int_t fakeTreeEntry = needToOverwriteEvent(pol::kVertical, fHeader->eventNumber);
    if(fakeTreeEntry > -1){
      overwriteHeader(fHeader, pol::kVertical, fakeTreeEntry);
    }
  }


  if(theStrat & kInsertedHPolEvents){
    Int_t fakeTreeEntry = needToOverwriteEvent(pol::kHorizontal, fHeader->eventNumber);
    if(fakeTreeEntry > -1){
      overwriteHeader(fHeader, pol::kHorizontal, fakeTreeEntry);
    }
  }

  return fHeader; 
}


pueo::RawEvent * pueo::Dataset::raw(bool force_load) 
{
  if (!fEventTree) return nullptr; 
  if (fEventTree->GetReadEntry() != fWantedEntry || force_load) 
  {
    fEventTree->GetEntry(fWantedEntry); 
  }
  return fHaveUsefulFile ? fUsefulEvent : 
              fRawEvent ? fRawEvent : fUsefulEvent; 
}


pueo::UsefulEvent * pueo::Dataset::useful(bool force_load) 
{

  if (!fEventTree) return nullptr; 

  if (fEventTree->GetReadEntry() != fWantedEntry || force_load) 
  {

    fEventTree->GetEntry(fWantedEntry); 
    fUsefulDirty = fRawEvent; //if reading UsefulEvents, then no need to do anything
  }
  
  if (fUsefulDirty)
  {
    if (!fUsefulEvent) 
    {
      fUsefulEvent = new UsefulEvent; 
    }

    fUsefulEvent->~UsefulEvent();
    new (fUsefulEvent) UsefulEvent(*fRawEvent, *header()); 
    fUsefulDirty = false; 
  }

  // This is the blinding implementation for the header

  if(theStrat & kInsertedVPolEvents){
    Int_t fakeTreeEntry = needToOverwriteEvent(pol::kVertical, fUsefulEvent->eventNumber);
    if(fakeTreeEntry > -1){
      overwriteEvent(fUsefulEvent, pol::kVertical, fakeTreeEntry);
    }
  }


  if(theStrat & kInsertedHPolEvents){
    Int_t fakeTreeEntry = needToOverwriteEvent(pol::kHorizontal, fUsefulEvent->eventNumber);
    if(fakeTreeEntry > -1){
      overwriteEvent(fUsefulEvent, pol::kHorizontal, fakeTreeEntry);
    }
  }


  if ((theStrat & kRandomizePolarity) && maybeInvertPolarity(fUsefulEvent->eventNumber))
  {
    // std::cerr << "Inverting event " << fUsefulEvent->eventNumber << std::endl;
    for(int ichan=0; ichan < k::NUM_DIGITIZED_CHANNELS; ichan++)
    {
      for(size_t samp=0; samp < fUsefulEvent->volts[ichan].size(); samp++)
      {
        if (ichan < k::NUM_RF_CHANNELS) fUsefulEvent->volts[ichan][samp] *= -1;
        fUsefulEvent->data[ichan][samp] *= -1; // do the pedestal subtracted data too
      }
    }
  }

  return fUsefulEvent;
}

// Calling this function on it's own is just for unblinding, please use honestly
Bool_t pueo::Dataset::maybeInvertPolarity(UInt_t eventNumber){
  // add additional check here for clarity, in case people call this function on it's own?
  if((theStrat & kRandomizePolarity) > 0){
    fRandy.SetSeed(eventNumber); // set seed from event number, makes this deterministic regardless of order events are processed
    Double_t aboveZeroFiftyPercentOfTheTime = fRandy.Uniform(-1, 1); // uniformly distributed random number between -1 and 1  
    return (aboveZeroFiftyPercentOfTheTime < 0);
  }
  return false;
}


bool pueo::Dataset::IsL2PhiBitSet(int pol, int L2bit, bool override_test,UInt_t test){
  if (L2bit < 0 || L2bit > 11) return false;
  if(!override_test){ 
    UInt_t thismask = fHeader->L2Mask;
    return ( thismask >> ((pol * 12) + L2bit)) & 1;
  }
  else return ( test >> ((pol * 12) + L2bit)) & 1;
}

bool pueo::Dataset::IsPolPhiTriggered(int pol, int phi, bool override_test, UInt_t test){
  if (phi < 1 || phi > 24) return false;
  int bit_a = -1;
  int bit_b = -1;
  if (pol == 0) {
    bit_a = pol0_to_bits[phi][0];
    bit_b = pol0_to_bits[phi][1];
  }
  else if (pol == 1) {
    // Subtracting 12 normalizes the global bits (12-23) down to local bits (0-11)
    bit_a = pol1_to_bits[phi][0] - 12;
    bit_b = pol1_to_bits[phi][1] - 12;
  }
  else return false; // Invalid pol
  return IsL2PhiBitSet(pol, bit_a,override_test,test) || IsL2PhiBitSet(pol, bit_b,override_test,test);
}

int pueo::Dataset::getEntry(int entryNumber)
{

  //invalidate the indices 
  fIndex = -1; 
  fCutIndex=-1; 
  
 
  if (entryNumber < 0 || entryNumber >= (fDecimated ? fDecimatedHeadTree : fHeadTree)->GetEntries())
  {
    fprintf(stderr,"Requested entry %d too big or small!\n", entryNumber); 
  }
  else
  {
    (fDecimated ? fDecimatedEntry : fWantedEntry) = entryNumber; 
    if (fDecimated)
    {
      fDecimatedHeadTree->GetEntry(fDecimatedEntry); 
      fWantedEntry = fHeadTree->GetEntryNumberWithIndex(fHeader->eventNumber); 

    }
    if (!fHaveUsefulFile) fUsefulDirty = true; 
    if (!fHaveGpsEvent) fGpsDirty = true; 
  }


  // use the header to set the PUEO version 
  version::setVersionFromUnixTime(header()->corrected_trigger_time.GetSec()); 

  return fDecimated ? fDecimatedEntry : fWantedEntry; 
}


int pueo::Dataset::getEvent(int eventNumber, bool quiet)
{

  int entry  =  (fDecimated ? fDecimatedHeadTree : fHeadTree)->GetEntryNumberWithIndex(eventNumber); 

  if (entry < 0 && (eventNumber < fHeadTree->GetMinimum("eventNumber") || eventNumber > fHeadTree->GetMaximum("eventNumber")))
  {
      if (!quiet) fprintf(stderr,"WARNING: event %lld not found in header tree\n", fWantedEntry); 
      if (fDecimated) 
      {
        if (!quiet) fprintf(stderr,"\tWe are using decimated tree, so maybe that's why?\n"); 
      }
      return -1; 
   }

  getEntry(entry);
  return fDecimated ? fDecimatedEntry : fWantedEntry; 
}
  
pueo::Dataset::~Dataset() 
{

  unloadRun(); 



  if (fHeader) 
    delete fHeader; 

  if (fUsefulEvent) 
  {
    delete fUsefulEvent; 
  }

  if (fRawEvent) 
    delete fRawEvent; 

  if (fGps) 
    delete fGps; 


  if (fTruth) 
    delete fTruth; 

  if (fCutList) 
    delete fCutList;

  // // Since we've set the directory to 0 for these,
  // // ROOT won't delete them when the fBlindFile is closed
  // // So we need to do it here.
  // for(int pol=0; pol < AnitaPol::kNotAPol; pol++){
  //   if(fBlindHeadTree[pol]){
  //     delete fBlindHeadTree[pol];
  //     fBlindHeadTree[pol] = NULL;
  //   }
  //   if(fBlindEventTree[pol]){
  //     delete fBlindEventTree[pol];
  //     fBlindEventTree[pol] = NULL;
  //   }
  //   if(fBlindHeader[pol]){
  //     delete fBlindHeader[pol];
  //     fBlindHeader[pol] = NULL;
  //   }
  //   if(fBlindEvent[pol]){
  //     delete fBlindEvent[pol];
  //     fBlindEvent[pol] = NULL;
  //   }
  // }

  if(fBlindFile){
    fBlindFile->Close();
    delete fBlindFile;
  }

  
}

bool  pueo::Dataset::loadRun(int run, DataDirectory dir, bool dec) 
{

  datadir = dir; 

  // stop loadRun() changing the ROOT directory
  // in case you book histograms or trees after instantiating AnitaDataset  
  const TString theRootPwd = gDirectory->GetPath();
  
  fDecimated = dec; 
  fIndices = 0; 

  currRun = run;

  unloadRun(); 
  fWantedEntry = 0; 

  const char * data_dir = getDataDir(dir); 

  if (strstr(data_dir,"https://") == data_dir)
  {
    static bool gtfo_davix = false;

     // Set up TWebFile because DAVIX is broken
    if (!gtfo_davix)
    {
          // tell ROOT to load all of its plugin handlers, otherwise the first time you open a file this will happen again and override what you are about to do after this
       gPluginMgr->LoadHandlersFromPluginDirs();

        // Override the plugin handler for web files to use the legacy TWebFile instead of the newer davix which seems to be buggy
       gPluginMgr->AddHandler("TFile", "^http[s]?:", "TWebFile","Net", "TWebFile(const char*,Option_t*)");
       gtfo_davix = true;
    }
  }
  //seems like a good idea 
  
  int version = (int) dir; 
  if (version>0) version::set(version); 

  //if decimated, try to load decimated tree

  if (fDecimated) 
  {

    fDecimatedEntry = 0; 
    TString fname = TString::Format("%s/run%d/decimatedHeadFile%d.root", data_dir, run, run); 
    TFile * f = openIfExists(fname.Data());

    if (f) 
    {
        filesToClose.push_back(f); 
        fDecimatedHeadTree = (TTree*) f->Get("headTree"); 
        if (!fDecimatedHeadTree) fDecimatedHeadTree = (TTree*) f->Get("headerTree");
        fDecimatedHeadTree->BuildIndex("eventNumber"); 
        fDecimatedHeadTree->SetBranchAddress("header",&fHeader); 
        fIndices = ((TTreeIndex*) fDecimatedHeadTree->GetTreeIndex())->GetIndex(); 
    }
    else
    {
      fprintf(stderr," Could not find decimated head file for run %d, giving up!\n", run); 
      fRunLoaded = false;
      return false; 
    }
  }
  else
  {
    fDecimatedHeadTree = 0; 
  }
  // try to load timed header file 
  
  // For telemetered crap 
  TString fname0 = TString::Format("%s/run%d/eventHeadFile%d.root", data_dir, run, run);
  TString fname1 = TString::Format("%s/run%d/timedHeadFile%d.root", data_dir, run, run); 
  TString fname2 = TString::Format("%s/run%d/headFile%d.root", data_dir, run, run); 
  TString fname3 = TString::Format("%s/run%d/SimulatedHeadFile%d.root", data_dir, run, run);
  TString fname4 = TString::Format("%s/run%d/SimulatedPueoHeadFile%d.root", data_dir, run, run);

  bool simulated = false; 

  if (TFile * f = openIfAnyExist(5, fname0.Data(), fname1.Data(), fname2.Data(), fname3.Data(), fname4.Data()))
  {

    if (strcasestr(f->GetName(),"Simulated")) simulated = true; 
    fprintf(stderr,"Using head file: %s\n",f->GetEndpointUrl()->GetUrl()); 
    filesToClose.push_back(f); 
    fHeadTree = (TTree*) f->Get("headTree"); 
    if (!fHeadTree) fHeadTree = (TTree*) f->Get("headerTree");
  }
  else 
  {
    fprintf(stderr,"Could not find head file for run %d, giving up!\n", run); 
    fRunLoaded = false;
    return false; 
  }

  if (!fDecimated) fHeadTree->SetBranchAddress("header",&fHeader); 

  fHeadTree->BuildIndex("eventNumber"); 

  if (!fDecimated) fIndices = ((TTreeIndex*) fHeadTree->GetTreeIndex())->GetIndex(); 

  //try to load gps event file  
  TString fname = TString::Format("%s/run%d/gpsEvent%d.root", data_dir, run, run);
  fname2 = TString::Format("%s/run%d/SimulatedGpsFile%d.root", data_dir, run, run); 
  fname3 = TString::Format("%s/run%d/SimulatedPueoGpsFile%d.root", data_dir, run, run); 
  if (TFile  * f = openIfAnyExist(3,fname.Data(),fname2.Data(), fname3.Data()))
  {
     filesToClose.push_back(f); 
     fGpsTree = (TTree*) f->Get("attitudeTree"); 
     fHaveGpsEvent = true; 

  }
  // load gps file instead
  else 
  {
    fname = TString::Format("%s/run%d/gpsFile%d.root", data_dir, run, run);
    if (TFile * f = openIfAnyExist(1, fname.Data()))
    {
       filesToClose.push_back(f); 
       fGpsTree = (TTree*) f->Get("attitudeTree"); 
       if (!fGpsTree->GetTreeIndex()) fGpsTree->BuildIndex("realTime","realTimeNsecs"); 
       fHaveGpsEvent = false; 
    }
    else
    {
//      fprintf(stderr,"Could not find gps file for run %d, using global file\n",run);
      char * attitude_override = getenv("PUEO_ATTITUDE_FILE");
      if (attitude_override)
      {
        f = TFile::Open(attitude_override);
      }

      if (!f)
      {
        fname = TString::Format("%s/attitude_postprocessed_wgs84.root", data_dir);
        fname2 = TString::Format("%s/attitude_postprocessed.root", data_dir);
        fname3 = TString::Format("%s/attitude.root", data_dir);
        f = openIfAnyExist(3,fname.Data(), fname2.Data(), fname3.Data());
      }

      if (!f)
      {
        std::cerr << "Bad attitude. GRRRRR. " << std::endl;

      }

      filesToClose.push_back(f);
      fGpsTree = (TTree*) f->Get("attitudeTree"); 
      if (!fGpsTree->GetTreeIndex()) fGpsTree->BuildIndex("realTime","realTimeNsecs");
      fHaveGpsEvent = false;
    }
  }

  if (fGpsTree) fGpsTree->SetBranchAddress("attitude",&fGps); 

  // try to load daq hsk (no simulation yet)
  fname = TString::Format("%s/daqhsk.root", data_dir);
  TString fname_parent = TString::Format("%s/../daqhsk.root", data_dir);
  if(TFile * f = openIfAnyExist(2, fname.Data(), fname_parent.Data())){
    if(verbose) fprintf(stdout,"Loading daqhsk file: %s\n", f->GetName());
    filesToClose.push_back(f);
    fDaqHskTree = (TTree*) f->Get("daqhskTree"); 
    if (!fDaqHskTree->GetTreeIndex()) fDaqHskTree->BuildIndex("l2_readout_time","l2_readout_timeNsecs"); // this should not run now that we have built the index by default in the file and saved it in there.
    fHaveDaqHskEvent = false;
  }
  if (fDaqHskTree) fDaqHskTree->SetBranchAddress("daqhsk",&fDaqH);
  else {
    std::cerr << "WARNING: did not load a DAQ housekeeping tree for run " << run << " in " << data_dir << std::endl; 
  }

  //try to load useful event file 

  fname = TString::Format("%s/run%d/usefulEventFile%d.root", data_dir, run, run);
  fname2 = TString::Format("%s/run%d/SimulatedEventFile%d.root", data_dir, run, run); 
  fname3 = TString::Format("%s/run%d/SimulatedPueoEventFile%d.root", data_dir, run, run); 
  if (TFile * f = openIfAnyExist(3, fname.Data(), fname2.Data(), fname3.Data()))
  {
     filesToClose.push_back(f); 
     fEventTree = (TTree*) f->Get("eventTree"); 
     fHaveUsefulFile = true; 
     fEventTree->SetBranchAddress("event",&fUsefulEvent); 
  }
  else 
  {
    fname = TString::Format("%s/run%d/eventFile%d.root", data_dir, run, run); 
    if (TFile *f = openIfExists(fname.Data()))
    {
       filesToClose.push_back(f); 
       fEventTree = (TTree*) f->Get("eventTree"); 
       fHaveUsefulFile = false; 
       fEventTree->SetBranchAddress("event",&fRawEvent); 
    }
  }

  if (!fEventTree) 
  {
    std::cerr << "WARNING: did not load an event tree for run " << run << " in " << data_dir << std::endl; 

  }
  

  //try to load truth 
  if (simulated)
  {
    fname = TString::TString::Format("%s/run%d/SimulatedTruthFile%d.root",data_dir,run,run);
    fname2 = TString::TString::Format("%s/run%d/SimulatedPueoTruthFile%d.root",data_dir,run,run);
    if (TFile* f = openIfAnyExist(2, fname.Data(), fname2.Data()))
    {
     filesToClose.push_back(f); 
     fTruthTree = (TTree*) f->Get("truthPueoTree"); 
     fTruthTree->SetBranchAddress("truth",&fTruth); 
    }
  }

  //load the first entry 
  getEntry(0); 
  

  fRunLoaded = true;

  // stop loadRun() changing the ROOT directory
  // in case you book histograms or trees after instantiating AnitaDataset
  gDirectory->cd(theRootPwd); 
  
  return true; 
}


int pueo::Dataset::previousEvent() 
{
  if (fIndex < 0) 
  {
    fIndex = TMath::BinarySearch(N(), fIndices, fDecimated ? fDecimatedEntry : fWantedEntry); 
  }

  if (fIndex >0) 
    fIndex--; 

  return nthEvent(fIndex); 
}


int pueo::Dataset::firstEvent()
{
  return nthEvent(0); 
}

int pueo::Dataset::lastEvent()
{
  return nthEvent(N()-1); 
}

int pueo::Dataset::nthEvent(int n)
{
  int ret = getEntry(fIndices[n]); 
  fIndex = n; 
  return ret; 
}



int pueo::Dataset::nextEvent() 
{
  if (fIndex < 0) 
  {
    fIndex = TMath::BinarySearch(N(), fIndices, fDecimated ? fDecimatedEntry : fWantedEntry); 
  }

  if (fIndex < N() -1)
    fIndex++; 

  return nthEvent(fIndex); 
}

int pueo::Dataset::N() const
{
  TTree* t = fDecimated? fDecimatedHeadTree : fHeadTree;
  return t ? t->GetEntries() : 0;
}

int pueo::Dataset::previousMinBiasEvent()
{
  if (fIndex < 0)
  {
    fIndex = TMath::BinarySearch(N(), fIndices, fDecimated ? fDecimatedEntry : fWantedEntry);
  }

  while(fIndex >= 0)
  {
    fIndex--;
    if(fIndex < 0)
    {
      loadRun(currRun - 1);
      fIndex = N() - 1;
    }
    fHeadTree->GetEntry(fIndex);
    if((fHeader->trigType&1) == 0) break;
  }
  
  return nthEvent(fIndex);
}

int pueo::Dataset::nextMinBiasEvent()
{
  if (fIndex < 0)
  {
    fIndex = TMath::BinarySearch(N(), fIndices, fDecimated ? fDecimatedEntry : fWantedEntry);
  }

  while(fIndex <= N()-1)
  {
    fIndex++;
    if(fIndex == N())
    {
      loadRun(currRun + 1);
      fIndex = 0;
    }
    fHeadTree->GetEntry(fIndex);
    if((fHeader->trigType&1) == 0) break;
  }
  
  return nthEvent(fIndex);
}


int pueo::Dataset::setCut(const TCut & cut)
{
  if (fCutList) 
  {
    delete fCutList; 
  }

  int n = (fDecimated? fDecimatedHeadTree : fHeadTree)->Draw(">>evlist1",cut,"goff"); 
  fCutList = (TEventList*) gDirectory->Get("evlist1");
  return n; 
}



int pueo::Dataset::NInCut() const
{

  if (fCutList)
  {
    return fCutList->GetN(); 
  }

  return -1; 
}

int pueo::Dataset::firstInCut() 
{
  return nthInCut(0); 
}

int pueo::Dataset::lastInCut() 
{
  return nthInCut(NInCut()-1); 
}


int pueo::Dataset::nthInCut(int i)
{
  if (!fCutList) 
    return -1; 
  int ret = getEntry(fCutList->GetEntry(i)); 

  fCutIndex = i;
  return ret;
}

int pueo::Dataset::nextInCut()
{
  if (!fCutList) return -1; 
  if (fCutIndex < 0) 
  {
    fCutIndex = TMath::BinarySearch(NInCut(), fCutList->GetList(), (Long64_t) (fDecimated ? fDecimatedEntry : fWantedEntry)); 
  }

  if (fCutIndex <  NInCut() - 1) 
  {
    fCutIndex++; 
  }
  return nthInCut(fCutIndex); 

}

int pueo::Dataset::previousInCut()
{
  if (!fCutList) return -1; 
  if (fCutIndex < 0) 
  {
    fCutIndex = TMath::BinarySearch(NInCut(), fCutList->GetList(),(Long64_t)  (fDecimated ? fDecimatedEntry : fWantedEntry)); 
  }

  if (fCutIndex >  0) 
  {
    fCutIndex--; 
  }
  return nthInCut(fCutIndex); 

}

int pueo::Dataset::setPlaylist(const char* playlist)
{
  if (!fPlaylist.empty()) 
  {
    fPlaylist.clear(); 
  }

  int n = loadPlaylist(playlist); 
  return n; 
}

int pueo::Dataset::NInPlaylist() const
{

  if (!fPlaylist.empty())
  {
    return fPlaylist.size(); 
  }

  return -1; 
}

int pueo::Dataset::firstInPlaylist() 
{
  return nthInPlaylist(0); 
}

int pueo::Dataset::lastInPlaylist() 
{
  return nthInPlaylist(NInPlaylist()-1); 
}


int pueo::Dataset::nthInPlaylist(int i)
{
  if (fPlaylist.empty()) return -1; 
	fPlaylistIndex = i;
	if(getCurrRun() != getPlaylistRun()) loadRun(getPlaylistRun());
  int ret = getEvent(getPlaylistEvent()); 

  return ret;
}

int pueo::Dataset::nextInPlaylist()
{
  if (fPlaylist.empty()) return -1; 
	if(fPlaylistIndex < 0) fPlaylistIndex = 0;
  if (fPlaylistIndex <  NInPlaylist() - 1) 
  {
    fPlaylistIndex++; 
  }
  return nthInPlaylist(fPlaylistIndex); 

}

int pueo::Dataset::previousInPlaylist()
{
  if (fPlaylist.empty()) return -1; 
	if(fPlaylistIndex < 0) fPlaylistIndex = 0;
  if (fPlaylistIndex >  0) 
  {
    fPlaylistIndex--; 
  }
  return nthInPlaylist(fPlaylistIndex); 

}



int pueo::Dataset::loadPlaylist(const char* playlist)
{
  std::vector<std::pair<int,int> > runEv;
  int rN;
  int evN;
  std::ifstream pl(playlist);
  while (pl >> rN >> evN )
  {
    runEv.push_back(std::pair<int,int>(rN,evN));
  }
  fPlaylist = std::move(runEv);
  return fPlaylist.size();
}




pueo::TruthEvent * pueo::Dataset::truth(bool force_reload) 
{

  if (!fTruthTree) return 0; 
  if (fTruthTree->GetReadEntry() != fWantedEntry || force_reload) 
  {
    fTruthTree->GetEntry(fWantedEntry); 
  }

  return fTruth; 
}

#include "pueo1-runinfo.h"


int pueo::Dataset::getRunAtTime(double t)
{

  int version = version::getVersionFromUnixTime(t); 

  if (version == 1)
  {
    return pueo1_find_run(t);
  }

  return -1;
}

void pueo::Dataset::zeroBlindPointers(){
  loadedBlindTrees = false;

  for(int pol=0; pol < pol::kNotAPol; pol++){
    fBlindHeadTree[pol] = NULL;
    fBlindEventTree[pol] = NULL;
    fBlindHeader[pol] = NULL;
    fBlindEvent[pol] = NULL;
  }

  fBlindFile = NULL;
}

TString pueo::Dataset::getDescription(BlindingStrategy strat){

  TString description = "Current strategy: ";

  if(strat == kNoBlinding){
    description = "No blinding. ";
  }

  if(strat & kInsertedVPolEvents){
    description += "VPol events inserted. ";
  }

  if(strat & kInsertedHPolEvents){
    description += "HPol events inserted. ";
  }

  if(strat & kRandomizePolarity){
    description += "Polarity randomized. ";
  }


  return description;
}

pueo::Dataset::BlindingStrategy pueo::Dataset::setStrategy(BlindingStrategy newStrat){
  theStrat = newStrat;
  return theStrat;
}


pueo::Dataset::BlindingStrategy pueo::Dataset::getStrategy(){
  return theStrat;
}

void pueo::Dataset::loadBlindTrees() {

   std::cerr << __PRETTY_FUNCTION__ << "not implemented yet for PUEO" << std::endl;
 }



void pueo::Dataset::loadHiCalGps(char which) {
  if(!fHiCalGpsFile[which-'A']){

    const TString theRootPwd = gDirectory->GetPath();    

    TString fName = TString::Format("%s/share/pueoCalib/H1b_GPS_time_interp.root", getenv("PUEO_UTIL_INSTALL_DIR"));
    fHiCalGpsFile[which-'A'] = TFile::Open(fName);
    fHiCalGpsTree[which-'A'] = (TTree*) fHiCalGpsFile[which-'A']->Get("Tpos");

    fHiCalGpsTree[which-'A']->BuildIndex("unixTime");

    fHiCalGpsTree[which-'A']->SetBranchAddress("longitude", &fHiCalLon[which-'A']);
    fHiCalGpsTree[which-'A']->SetBranchAddress("latitude", &fHiCalLat[which-'A']);
    fHiCalGpsTree[which-'A']->SetBranchAddress("altitude", &fHiCalAlt[which-'A']);
    fHiCalGpsTree[which-'A']->SetBranchAddress("unixTime", &fHiCalUnixTime[which-'A']);

    gDirectory->cd(theRootPwd);
  }
}



/** 
 * Where was hical? Uses the current header realTime to query the hical gps tree...
 * 
 * @param longitude hical position
 * @param latitude hical position
 * @param altitude hical position
 */
void pueo::Dataset::hiCal(char which, Double_t& longitude, Double_t& latitude, Double_t& altitude) {
  UInt_t realTime = fHeader ? fHeader->corrected_trigger_time.GetSec() : 0;
  hiCal(which, realTime, longitude, latitude, altitude);
}



/** 
 * Where was hical at a particular time?
 * 
 * @param longitude hical position
 * @param latitude hical position
 * @param altitude hical position
 * @param realTime unixTime stamp of the gps tree
 */
void pueo::Dataset::hiCal(char which, UInt_t realTime, Double_t& longitude, Double_t& latitude, Double_t& altitude) {
  loadHiCalGps(which);
  Long64_t entry = fHiCalGpsTree[which-'A']->GetEntryNumberWithIndex(realTime);

  if(entry > 0){
    fHiCalGpsTree[which-'A']->GetEntry(entry);
    longitude = fHiCalLon[which-'A'];
    latitude = fHiCalLat[which-'A'];
    const double feetToMeters = 0.3048;
    altitude = fHiCalAlt[which-'A']*feetToMeters;
  }
  else{
    longitude = -9999;
    latitude = -9999;
    altitude = -9999;
  }
}



/**
 * Loop through list of events to overwrite for a given polarisation and return the fakeTreeEntry we need to overwrite
 *
 * @param pol is the polarity to consider blinding
 * @param eventNumber is the eventNumber, obviously
 *
 * @return -1 if we don't overwrite, the entry in the fakeTree otherwise
 */
Int_t pueo::Dataset::needToOverwriteEvent(pol::pol_t pol, UInt_t eventNumber){

  Int_t fakeTreeEntry = -1;
  for(UInt_t i=0; i < polarityOfEventToInsert.size(); i++){
    if(polarityOfEventToInsert.at(i)==pol && eventNumber == eventsToOverwrite.at(i)){
      fakeTreeEntry = fakeTreeEntries.at(i);
      break;
    }
  }
  return fakeTreeEntry;
}

void pueo::Dataset::overwriteHeader(RawHeader* header, pol::pol_t pol, Int_t fakeTreeEntry){

  Int_t numBytes = fBlindHeadTree[pol]->GetEntry(fakeTreeEntry);

  if(numBytes <= 0){
    std::cerr << "Warning in " << __PRETTY_FUNCTION__ << ", I read " << numBytes << " from the blinding tree " << fBlindHeadTree[pol]->GetName()
              << ". This probably means the salting blinding is broken" << std::endl;    
  }

  // Retain some of the header data for camouflage
  TTimeStamp trigger_time = header->corrected_trigger_time;
  UInt_t event_number = header->eventNumber;
  Int_t run = header->run;

  (*header) = (*fBlindHeader[pol]);

  header->corrected_trigger_time = trigger_time;
  header->eventNumber = event_number;
  header->run = run;

}

void pueo::Dataset::overwriteEvent(UsefulEvent* useful, pol::pol_t pol, Int_t fakeTreeEntry){

  Int_t numBytes = fBlindEventTree[pol]->GetEntry(fakeTreeEntry);
  if(numBytes <= 0){
    std::cerr << "Warning in " << __PRETTY_FUNCTION__ << ", I read " << numBytes << " from the blinding tree " << fBlindEventTree[pol]->GetName()
              << ". This probably means the salting blinding is broken" << std::endl;    
  }
  

  UInt_t eventNumber = useful->eventNumber;
  /*
  UInt_t surfEventIds[NUM_SURF] = {0};
  UChar_t wrongLabs[NUM_SURF*NUM_CHAN] = {0};
  UChar_t rightLabs[NUM_SURF*NUM_CHAN] = {0};
  for(int surf=0; surf < NUM_SURF; surf++){
    surfEventIds[surf] = useful->surfEventId[surf];

    for(int chan=0; chan < NUM_CHAN; chan++){
      const int chanIndex = surf*NUM_CHAN + chan;
      wrongLabs[chanIndex] = UChar_t(fBlindEvent[pol]->getLabChip(chanIndex));
      rightLabs[chanIndex] = UChar_t(useful->getLabChip(chanIndex));
      // std::cout << chanIndex << "\t" << chipIdFlags[chanIndex] << "\t" << (chipIdFlags[chanIndex] & 0x3) << std::endl;
    }
  }
  */

  (*useful) = (*fBlindEvent[pol]);

  useful->eventNumber = eventNumber;
  /*
  for(int surf=0; surf < NUM_SURF; surf++){
    useful->surfEventId[surf] = surfEventIds[surf];

    // here we manually set the bits in the chipId flag that correspond to the lab chip
    // this ensures that as you click through magic display the LABS will still go A->B->C->D->A...
    for(int chan=0; chan < NUM_CHAN; chan++){

      const int chanIndex = surf*NUM_CHAN + chan;
      // std::cerr << useful->chipIdFlag[chanIndex] << "\t";
      useful->chipIdFlag[chanIndex] -= wrongLabs[chanIndex];
      // std::cerr << useful->chipIdFlag[chanIndex] << "\t";
      useful->chipIdFlag[chanIndex] += rightLabs[chanIndex];
      // std::cerr << useful->chipIdFlag[chanIndex] << std::endl;


    }
  }
  */

}







