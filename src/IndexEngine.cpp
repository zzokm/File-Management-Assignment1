#include "IndexEngine.h"
#include "StorageEngine.h"
#include <fstream>
#include <cstring>
#include <filesystem>

using namespace std;

static void ensureInvertedFile(const string& path) {
    filesystem::create_directories("data");
    ifstream in(path, ios::binary);
    if (!in.is_open()) {
        ofstream out(path, ios::binary);
    }
}

void IndexEngine::initInvertedFiles() {
    filesystem::create_directories("data");
    ensureInvertedFile(DOC_NAME_INV_FILE);
    ensureInvertedFile(DOC_SPEC_INV_FILE);
    ensureInvertedFile(APP_DOCID_INV_FILE);
}

int IndexEngine::binarySearchPrimary(const vector<PrimaryIndexEntry>& index, const string& key) const {
    int l = 0, r = (int)index.size() - 1;
    while (l <= r) {
        int mid = (l + r) / 2;
        if (index[mid].key == key) return index[mid].offset;
        if (index[mid].key < key) l = mid + 1;
        else r = mid - 1;
    }
    return -1;
}

void IndexEngine::insertPrimary(vector<PrimaryIndexEntry>& index, const string& key, int offset) {
    // If the key already exists, do not insert it again
    if (binarySearchPrimary(index, key) != -1) {
        return;
    }

    int l = 0, r = (int)index.size() - 1;
    int pos = index.size();
    while (l <= r) {
        int mid = (l + r) / 2;
        if (index[mid].key >= key) {
            pos = mid;
            r = mid - 1;
        } else {
            l = mid + 1;
        }
    }
    // Insert the new entry at the correct position to maintain sorted order
    index.push_back({"", 0});
    for (int i = (int)index.size() - 1; i > pos; --i) {
        index[i] = index[i - 1];
    }
    index[pos] = {key, offset};
    // index.insert(index.begin() + pos, {key, offset});
}

void IndexEngine::deletePrimary(vector<PrimaryIndexEntry>& index, const string& key) {
    int l = 0, r = (int)index.size() - 1;
    while (l <= r) {
        int mid = (l + r) / 2;
        if (index[mid].key == key) {
            for (int i = mid; i + 1 < (int)index.size(); ++i) index[i] = index[i + 1];
            index.pop_back();
            // index.erase(index.begin() + mid);
            return;
        }
        if (index[mid].key < key) l = mid + 1;
        else r = mid - 1;
    }
}

void IndexEngine::updatePrimaryKey(vector<PrimaryIndexEntry>& index, const string& oldKey, const string& newKey, int offset) {
    // If the new key exists and is different from the old key, do not update to avoid duplicates
    if (newKey != oldKey && binarySearchPrimary(index, newKey) != -1) return;
    deletePrimary(index, oldKey);
    insertPrimary(index, newKey, offset);
}

void IndexEngine::updateDoctorIDIndexes(const string& oldID, const string& newID, int offset) {
    if (oldID.empty() || newID.empty() || oldID == newID) return;
    if (binarySearchPrimary(docPrimary, oldID) == -1 || binarySearchPrimary(docPrimary, newID) != -1) return;

    // Replace the doctor's ID in doctor-name and specialty inverted lists.
    // [UPDATED] Copy the secondary keys first because deletion can erase an index entry.
    vector<string> nameKeys, specialtyKeys;
    for (const auto& entry : docNameSec) nameKeys.push_back(entry.secondaryKey);
    for (const auto& entry : docSpecSec) specialtyKeys.push_back(entry.secondaryKey);
    for (const string& secKey : nameKeys) {
        vector<string> values = getFromSecondary(docNameSec, DOC_NAME_INV_FILE, secKey);
        for (const string& value : values) if (value == oldID) {
            deleteFromSecondary(docNameSec, DOC_NAME_INV_FILE, secKey, oldID);
            addSecondary(docNameSec, DOC_NAME_INV_FILE, secKey, newID);
            break;
        }
    }
    for (const string& secKey : specialtyKeys) {
        vector<string> values = getFromSecondary(docSpecSec, DOC_SPEC_INV_FILE, secKey);
        for (const string& value : values) if (value == oldID) {
            deleteFromSecondary(docSpecSec, DOC_SPEC_INV_FILE, secKey, oldID);
            addSecondary(docSpecSec, DOC_SPEC_INV_FILE, secKey, newID);
            break;
        }
    }

    // Move all appointments from the old Doctor-ID bucket to the new one.
    vector<string> appointments = getFromSecondary(appDocIdSec, APP_DOCID_INV_FILE, oldID);
    for (const string& appointmentID : appointments) {
        deleteFromSecondary(appDocIdSec, APP_DOCID_INV_FILE, oldID, appointmentID);
        addSecondary(appDocIdSec, APP_DOCID_INV_FILE, newID, appointmentID);
    }
    updatePrimaryKey(docPrimary, oldID, newID, offset);
}

int IndexEngine::binarySearchSecondary(const vector<SecondaryIndexEntry>& index, const string& secKey) const {
    int l = 0, r = (int)index.size() - 1;
    while (l <= r) {
        int mid = (l + r) / 2;
        if (index[mid].secondaryKey == secKey) return mid; // returns the index of the starting location of the corresponding inverted list.
        if (index[mid].secondaryKey < secKey) l = mid + 1;
        else r = mid - 1;
    }
    return -1;
}

void IndexEngine::addSecondary(vector<SecondaryIndexEntry>& index, const string& file, const string& secKey, const string& primaryKey) {
    filesystem::create_directories("data");
    ensureInvertedFile(file);

    // Reject invalid/oversized keys
    if (secKey.empty() || primaryKey.empty() || primaryKey.size() > sizeof(InvertedNode::primaryKey)) return;
    int pos = binarySearchSecondary(index, secKey);

    // Prevent duplicate primary-key associations in the same list (No two secondary keys can have the same primary key).
    if (pos != -1) {
        vector<string> values = getFromSecondary(index, file, secKey);
        for (const string& value : values) if (value == primaryKey) return;
    }

    InvertedNode node;
    memset(&node, ' ', sizeof(InvertedNode)); // Initialize the new node with spaces
    memcpy(node.primaryKey, primaryKey.data(), min(primaryKey.size(), sizeof(node.primaryKey))); // Copy the primary key into the node

    // If the secondary key exists, link the new node to the existing list
    if (pos != -1) {
        node.nextOffset = index[pos].headOffset; // Link the new node to the previous head of the inverted list
    } 
    // If the secondary key does not exist, create a new entry in the secondary index
    else {
        node.nextOffset = -1;
        int l = 0, r = (int)index.size() - 1;
        pos = index.size();
        while (l <= r) {
            int mid = (l + r) / 2;
            if (index[mid].secondaryKey >= secKey) {
                pos = mid;
                r = mid - 1;
            } else {
                l = mid + 1;
            }
        }
        index.insert(index.begin() + pos, {secKey, -1});
    }

    fstream fs(file, ios::binary | ios::in | ios::out);
    fs.seekp(0, ios::end);
    int offset = fs.tellp(); // Get the current end of the file to determine where to write the new node
    fs.write((char*)&node, sizeof(InvertedNode));

    index[pos].headOffset = offset;
}

vector<string> IndexEngine::getFromSecondary(const vector<SecondaryIndexEntry>& index, const string& file, const string& secKey) {
    vector<string> results;
    int pos = binarySearchSecondary(index, secKey);
    if (pos == -1) return results;

    ifstream in(file, ios::binary);
    int curr = index[pos].headOffset; // gets the byte offset of the first node.
    // Traverse the linked list of inverted nodes and collect the primary keys
    while (curr != -1) {
        in.seekg(curr);
        InvertedNode node;
        in.read((char*)&node, sizeof(InvertedNode));
        results.push_back(trim(node.primaryKey, sizeof(node.primaryKey))); // Add the primary key to the results vector without spaces
        curr = node.nextOffset;
    }
    return results;
}

void IndexEngine::deleteFromSecondary(vector<SecondaryIndexEntry>& index, const string& file, const string& secKey, const string& primaryKey) {
    int pos = binarySearchSecondary(index, secKey);
    if (pos == -1) return;

    fstream fs(file, ios::binary | ios::in | ios::out);
    int curr = index[pos].headOffset;
    int prev = -1;

    while (curr != -1) {
        fs.seekg(curr);
        InvertedNode node;
        fs.read((char*)&node, sizeof(InvertedNode));

        if (trim(node.primaryKey, sizeof(node.primaryKey)) == primaryKey) {
            // The node to be deleted is the first node
            if (prev == -1) {
                index[pos].headOffset = node.nextOffset; // Update the head of the inverted list to the next node
            } 
            // The node to be deleted is not the first node
            else {
                fs.seekg(prev);
                InvertedNode prevNode;
                fs.read((char*)&prevNode, sizeof(InvertedNode));
                prevNode.nextOffset = node.nextOffset; // Link the previous node to the next node, effectively removing the current node from the list
                fs.seekp(prev);
                fs.write((char*)&prevNode, sizeof(InvertedNode));
            }
            break;
        }
        prev = curr;
        curr = node.nextOffset;
    }

    if (index[pos].headOffset == -1) {
        index.erase(index.begin() + pos);
    }
}

// Rebuild the index from the storage files from scratch
void IndexEngine::rebuild() {
    filesystem::create_directories("data");
    docPrimary.clear();
    appPrimary.clear();
    docNameSec.clear();
    docSpecSec.clear();
    appDocIdSec.clear();

    initInvertedFiles();
    ofstream(DOC_NAME_INV_FILE, ios::binary | ios::trunc);
    ofstream(DOC_SPEC_INV_FILE, ios::binary | ios::trunc);
    ofstream(APP_DOCID_INV_FILE, ios::binary | ios::trunc);

    ifstream docF(StorageEngine::DOCTORS_FILE, ios::binary);
    if (docF.is_open()) {
        docF.seekg(0, ios::end);
        int end = docF.tellg(), offset = 4;
        // ensures there is enough space for a complete record.
        while (offset + sizeof(DoctorRecord) <= end) {
            DoctorRecord d;
            if (StorageEngine::readDoctor(offset, d)) {
                string id = trim(d.doctorID, sizeof(d.doctorID));
                insertPrimary(docPrimary, id, offset);
                addSecondary(docNameSec, DOC_NAME_INV_FILE, trim(d.doctorName, sizeof(d.doctorName)), id);
                addSecondary(docSpecSec, DOC_SPEC_INV_FILE, trim(d.specialty, sizeof(d.specialty)), id);
            }
            offset += sizeof(DoctorRecord);
        }
    }

    ifstream appF(StorageEngine::APPOINTMENTS_FILE, ios::binary);
    if (appF.is_open()) {
        appF.seekg(0, ios::end);
        int end = appF.tellg(), offset = 4;
        while (offset + sizeof(AppointmentRecord) <= end) {
            AppointmentRecord a;
            if (StorageEngine::readAppointment(offset, a)) {
                string id = trim(a.appointmentID, sizeof(a.appointmentID));
                insertPrimary(appPrimary, id, offset);
                addSecondary(appDocIdSec, APP_DOCID_INV_FILE, trim(a.doctorID, sizeof(a.doctorID)), id);
            }
            offset += sizeof(AppointmentRecord);
        }
    }
}
